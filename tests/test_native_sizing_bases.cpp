// R5 L3: kernel sizing bases and fractional reduces on a bare native host.
// Every scenario drives NativeStrategyHost only; nothing here includes a
// source or compat header, and the last case proves the Pine adapter never
// names the new value kinds.
#include "native_terms_fixture.hpp"

#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace r4_test;
using namespace r4_terms;

static_assert(std::variant_size_v<no::OrderIntent> == 6);
static_assert(std::is_same_v<std::variant_alternative_t<5, no::OrderIntent>, no::Sized>);
static_assert(std::variant_size_v<no::ReductionSize> == 3);
static_assert(std::is_same_v<std::variant_alternative_t<2, no::ReductionSize>, no::ScopeFraction>);
static_assert(std::variant_size_v<no::SizeBasis> == 2);
static_assert(std::is_same_v<std::variant_alternative_t<0, no::SizeBasis>, no::CashValue>);

namespace {

// --- request builders ------------------------------------------------------

no::Request sized_open(no::SizeBasis basis,
                       no::Side side = no::Side::Long,
                       no::SizeTime time = no::SizeTime::AtMatch,
                       bool reserve_fee = false,
                       const char* label = "kernel-open") {
    no::Sized sized;
    sized.side = side;
    sized.basis = basis;
    sized.time = time;
    sized.reserve_percent_fee = reserve_fee;
    no::Request out;
    out.intent = sized;
    out.label = label;
    return out;
}

no::Request fraction_close(double fraction,
                           no::ScopeClaim claim = no::ScopeClaim::Gross,
                           const char* label = "fraction-close",
                           no::ScopeBasis basis = no::ScopeBasis::AtMatch) {
    no::Request out;
    out.intent = no::Reduce{no::ScopeFraction{fraction, claim, basis}};
    out.label = label;
    return out;
}

// --- the hand computation the differential control uses --------------------

// Mirrors the kernel's quantity step: the largest grid multiple at or below
// the quotient, keeping an already-on-grid binary64 value as it stands.
//
// Expectation corrected: the mirror no longer adds the 1e-6 step epsilon.
// floor(u/step + 1e-6)*step can exceed the quotient, which is the grid-floor
// bug this lane fixes; the only tolerance is quantity_on_grid.
double hand_floor(double units, double step) {
    if (!(units > 0.0) || !(step > 0.0)) return units;
    if (no::quantity_on_grid(units, step)) return units;
    double n = std::floor(units / step);
    while ((n + 1.0) * step <= units) n += 1.0;
    while (n >= 1.0 && n * step > units) n -= 1.0;
    return n >= 1.0 ? n * step : 0.0;
}

double hand_units(double cash, double price, double point_value, double fx) {
    return cash / (price * point_value * fx);
}

// --- shared assertions -----------------------------------------------------

void same_applied(const no::ExecutionAppliedEvent& a, const no::ExecutionAppliedEvent& b) {
    CHECK(a.ordinal == b.ordinal);
    CHECK(bits(a.raw_price) == bits(b.raw_price));
    CHECK(bits(a.resolved_price) == bits(b.resolved_price));
    CHECK(bits(a.current_ticket) == bits(b.current_ticket));
    CHECK(bits(a.closed_units) == bits(b.closed_units));
    CHECK(bits(a.opened_units) == bits(b.opened_units));
    CHECK(bits(a.filled_working) == bits(b.filled_working));
    CHECK(a.opened_lot_incarnation == b.opened_lot_incarnation);
    CHECK(a.cycle_after == b.cycle_after);
    CHECK(a.terminal == b.terminal);
}

void same_book(const TermsHost& a, const TermsHost& b) {
    REQUIRE(a.lots().size() == b.lots().size());
    for (std::size_t i = 0; i < a.lots().size(); ++i) {
        CHECK(bits(a.lots()[i].qty) == bits(b.lots()[i].qty));
        CHECK(bits(a.lots()[i].price) == bits(b.lots()[i].price));
        CHECK(bits(a.lots()[i].entry_commission_account)
              == bits(b.lots()[i].entry_commission_account));
    }
    CHECK(bits(a.net()) == bits(b.net()));
}

// One opening per run, executed through the guarded current-execution target
// on the first calculation.
no::ExecutionAppliedEvent open_once(TermsHost& host, const NativeRunSpec& setup,
                                    const no::Request& request,
                                    std::initializer_list<double> prices) {
    std::optional<no::ExecutionAppliedEvent> applied;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        if (applied) return;
        applied = apply(h, put(h, request));
    };
    run(host, setup, prices);
    completed(host);
    REQUIRE(applied);
    return *applied;
}

// --- 1. differential: Sized vs a host-resolved HostSized on the same facts --

void differential_sized_matches_hand_resolved_host_sized() {
    struct Case {
        const char* name;
        double price;
        NativeFeeKind fee_kind;
        double fee_value;
        bool reserve_fee;
        std::optional<double> grid;
    };
    const Case cases[] = {
        {"zero fee, no grid", 100.0, NativeFeeKind::CashPerExecution, 0.0, false, std::nullopt},
        {"percent fee reserve", 100.0, NativeFeeKind::Percent, 0.001, true, std::nullopt},
        {"quantity grid", 300.0, NativeFeeKind::CashPerExecution, 0.0, false, 1.0},
    };
    for (const auto& row : cases) {
        auto setup = spec("l3-differential");
        setup.fee_kind = row.fee_kind;
        setup.fee_value = row.fee_value;
        setup.quantity_grid = row.grid;

        TermsHost kernel;
        const auto kernel_applied = open_once(
            kernel, setup,
            sized_open(no::EquityFraction{1.0}, no::Side::Long, no::SizeTime::AtMatch,
                       row.reserve_fee),
            {row.price});

        TermsHost hand;
        const bool reserve = row.reserve_fee && row.fee_kind == NativeFeeKind::Percent;
        const double fee_value = row.fee_value;
        const auto grid = row.grid;
        hand.resolver = [&hand, reserve, fee_value, grid](
                const NativeExecutionTermsFacts& facts) {
            const double price = facts.default_resolved_price;
            double cash = hand.native_marked_equity(price);
            // Expectation corrected: the reserve divides by 1 + fee_value/100,
            // not 1 + fee_value. NativeRunSpec::fee_value is a percent, and
            // the charge it reserves against is fee_value/100 of the notional
            // (engine.hpp calc_commission).
            if (reserve) cash /= 1.0 + fee_value / 100.0;
            // HostSized answers pass through without a cut, so the host must count the steps.
            // derived from rule 18c: every size is cut down to whole units (1e-8 without a declared step), never rounded up.
            // expectation corrected: 99.99900000999989 -> 99.99900000, because the reserve leaves just under the next step.
            const double quotient = hand_units(cash, price, 1.0, facts.active_fx);
            const double units = hand_floor(quotient, grid.value_or(1e-8));
            return no::ExecutionTerms{price, units, no::OpeningShape::Transact};
        };
        const auto hand_applied = open_once(
            hand, setup, host_open(no::Side::Long, "kernel-open"), {row.price});

        scenario = row.name;
        same_applied(kernel_applied, hand_applied);
        same_book(kernel, hand);
        CHECK(kernel_applied.opened_units > 0.0);
        if (row.grid) CHECK(no::quantity_on_grid(kernel_applied.opened_units, *row.grid));
        // The host saw the kernel resolution before it answered.
        REQUIRE(!hand.resolved_facts.empty());
        CHECK(std::holds_alternative<no::RemainingDeferred>(hand.resolved_facts.back().remaining));
        REQUIRE(!kernel.resolved_facts.empty());
        const auto* published = std::get_if<no::RemainingUnits>(
            &kernel.resolved_facts.back().remaining);
        REQUIRE(published);
        CHECK(bits(published->q) == bits(kernel_applied.opened_units));
    }
}

// The percent fee reserve is spelled in the run spec's own unit. fee_value is
// a PERCENT (native_run_spec.hpp:314) and the charge is fee_value / 100 of the
// account notional (engine.hpp calc_commission), so a 0.1 % fee must reserve
// 0.1 % of the sizing cash, not 10 % of it.
//
// The measured R5 R2 facts: 10 000 of capital, a 100.0 price, a one-unit
// quantity grid and TradingView's 0.1 % commission. The adapter books 49; the
// pre-fix kernel divided by 1 + 0.1 and booked 45.
void the_percent_fee_reserve_is_spelled_in_percent() {
    auto setup = spec("l3-fee-percent");
    setup.fee_kind = NativeFeeKind::Percent;
    setup.fee_value = 0.1;                 // 0.1 %, exactly as the run charges it
    setup.quantity_grid = 1.0;

    TermsHost host;
    const auto applied = open_once(
        host, setup,
        sized_open(no::EquityFraction{0.5}, no::Side::Long, no::SizeTime::AtMatch,
                   /*reserve_fee=*/true),
        {100.0});
    scenario = "percent fee reserve is a percent";
    const double reserved = 0.5 * 10000.0 / (1.0 + 0.1 / 100.0);
    const double wrong = 0.5 * 10000.0 / (1.0 + 0.1);
    CHECK(bits(applied.opened_units) == bits(std::floor(reserved / 100.0)));
    CHECK(bits(applied.opened_units) == bits(49.0));
    // The pre-fix formula is a different, measurably worse number.
    CHECK(std::floor(wrong / 100.0) == 45.0);
    CHECK(bits(applied.opened_units) != bits(45.0));

    // The reserve is the exact inverse of the charge the same run books: the
    // notional plus its commission is within one grid step of the basis.
    const double notional = applied.opened_units * 100.0;
    const double fee = notional * (0.1 / 100.0);
    CHECK(notional + fee <= 0.5 * 10000.0);
    CHECK(notional + fee + 100.0 > 0.5 * 10000.0);

    // rules :206-207. A per-unit fee raises the divisor to 100.1;
    // a per-order fee leaves 4999.9 to spend. Both buy 49 whole units.
    for (const NativeFeeKind kind : {NativeFeeKind::CashPerUnit,
                                     NativeFeeKind::CashPerExecution}) {
        auto other = spec("l3-fee-other");
        other.fee_kind = kind;
        other.fee_value = 0.1;
        other.quantity_grid = 1.0;
        TermsHost cash_fee;
        const auto row = open_once(
            cash_fee, other,
            sized_open(no::EquityFraction{0.5}, no::Side::Long, no::SizeTime::AtMatch,
                       /*reserve_fee=*/true),
            {100.0});
        // expectation corrected: 50 -> 49, because both cash fees are reserved on equity sizing.
        CHECK(bits(row.opened_units) == bits(49.0));
    }
}

// The grid floor is the largest grid multiple AT OR BELOW the quotient.
//
// The measured R5 R2 fact: a 2.9999995-unit quotient on a one-unit grid. The
// adapter's own money floor books 2. The pre-fix kernel computed
// floor(u/step + 1e-6)*step = 3, which is ABOVE the quotient, so the
// `floored < units` guard handed the raw quotient back, representable_units
// refused it as off-grid and the request died as TermsUnresolved with no
// trade at all.
void the_grid_floor_never_lands_above_the_quotient() {
    auto setup = spec("l3-grid-floor");
    setup.quantity_grid = 1.0;

    // 0.029999995 of 10 000 at a price of 100 is exactly 2.9999995 units.
    TermsHost host;
    const auto applied = open_once(
        host, setup, sized_open(no::EquityFraction{0.029999995}), {100.0});
    scenario = "grid floor stays at or below the quotient";
    const double quotient = 0.029999995 * 10000.0 / 100.0;
    CHECK(bits(quotient) == bits(2.9999995));
    CHECK(bits(applied.opened_units) == bits(2.0));
    CHECK(applied.opened_units <= quotient);
    CHECK(no::quantity_on_grid(applied.opened_units, 1.0));
    CHECK(host.lots().size() == 1);

    // "r(money) divided by price × point value, then cut down to whole steps by its decimal digits: a quotient that lies on a step is a whole one."
    // Admission to the grid does not give the quotient another step.
    const double near_three = std::nextafter(3.0, 0.0);
    CHECK(no::quantity_on_grid(near_three, 1.0));
    TermsHost below;
    const auto cut = open_once(
        below, setup,
        sized_open(no::CashValue{near_three * 100.0}), {100.0});
    scenario = "round cash before counting steps";
    CHECK(cut.opened_units == 3.0);

    // A quotient at or above one step is never refused for being off the grid.
    for (const double cash : {100.0, 199.0, 250.0, 299.9999, 1000.0}) {
        TermsHost fundable;
        const auto row = open_once(
            fundable, setup, sized_open(no::CashValue{cash}), {100.0});
        scenario = "a fundable quotient is never refused";
        const double raw = cash / 100.0;
        CHECK(row.opened_units >= 1.0);
        CHECK(row.opened_units <= raw);
        CHECK(raw - row.opened_units < 1.0);
        CHECK(no::quantity_on_grid(row.opened_units, 1.0));
    }
}

// --- 2. cash value, and the acceptance/match sizing point ------------------

void cash_value_units_are_exact_and_the_sizing_point_matters() {
    for (const double price : {8.0, 300.0}) {
        TermsHost host;
        const auto applied = open_once(host, spec("l3-cash"),
                                       sized_open(no::CashValue{1000.0}), {price});
        scenario = "cash value exactness";
        // derived from rule 18c: every size is cut down to whole units (1e-8 without a declared step), never rounded up.
        // expectation corrected: 3.3333333333333335 -> 3.33333333, because 1000 at 300 buys 333333333 whole units.
        CHECK(bits(applied.opened_units) == bits(hand_floor(1000.0 / price, 1e-8)));
        CHECK(bits(applied.resolved_price) == bits(price));
    }

    // A market request accepted on bar 0 rests to bar 1's open. AtAcceptance
    // freezes bar 0's close; AtMatch resolves against the bar 1 open.
    auto setup = spec("l3-sizing-point");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    TermsHost host;
    std::vector<double> opened;
    host.notification = [&](Host&, const no::ExecutionAppliedEvent& event) {
        opened.push_back(event.opened_units);
    };
    bool submitted = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        if (submitted) return;
        submitted = true;
        put(h, sized_open(no::CashValue{1000.0}, no::Side::Long,
                          no::SizeTime::AtAcceptance, false, "frozen"));
        put(h, sized_open(no::CashValue{1000.0}, no::Side::Long,
                          no::SizeTime::AtMatch, false, "at-match"));
    };
    run(host, setup, {100.0, 200.0, 200.0});
    completed(host);
    scenario = "acceptance vs match sizing point";
    REQUIRE(opened.size() == 2);
    CHECK(bits(opened[0]) == bits(10.0));
    CHECK(bits(opened[1]) == bits(5.0));
}

void the_signal_price_marks_the_book_at_the_match() {
    auto setup = spec("signal-equity");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    TermsHost host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(10.0));
        no::Sized add{no::Side::Long, no::EquityFraction{0.5},
                      no::SizeTime::AtMatch, no::SizePrice::Signal};
        put(h, {add, "add", ""});
    };
    run(host, setup, {100.0, 200.0});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].opened_units == 10.0 && fills[0].resolved_price == 200.0);
    CHECK(fills[1].resolved_price == 200.0);
    // The first fill loses 1000 when marked at the frozen signal of 100.
    // Half of 9000 buys 45, versus 50 at the call or 25 at the open.
    CHECK(fills[1].opened_units == 45.0);
}

// --- 3. rejections ---------------------------------------------------------

void invalid_bases_are_rejected_and_dust_is_unresolved() {
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        if (reached) return;
        reached = true;
        const no::Request rejected[] = {
            sized_open(no::EquityFraction{0.0}),
            sized_open(no::EquityFraction{1.5}),
            sized_open(no::EquityFraction{std::numeric_limits<double>::quiet_NaN()}),
            sized_open(no::CashValue{0.0}),
            sized_open(no::CashValue{-10.0}),
            fraction_close(0.0),
            fraction_close(1.5),
        };
        for (const auto& request : rejected) {
            const auto result = h.submit(request);
            CHECK(result.status == no::SubmitStatus::Rejected);
            REQUIRE(result.reason.has_value());
            CHECK(*result.reason == no::RequestRejectReason::InvalidQuantityBasis);
            CHECK(!result.handle.has_value());
        }
        // The boundary values stay accepted.
        CHECK(h.submit(sized_open(no::EquityFraction{1.0})).status
              == no::SubmitStatus::Accepted);
        CHECK(h.submit(fraction_close(1.0)).status == no::SubmitStatus::Accepted);
    };
    run(host, spec("l3-reject"), {100.0});
    completed(host);
    CHECK(reached);

    // Below one grid step after snapping: the basis is not representable and
    // the candidate reports TermsUnresolved rather than a zero-unit fill.
    auto setup = spec("l3-dust");
    setup.quantity_grid = 1.0;
    TermsHost dust;
    bool dust_reached = false;
    dust.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        if (dust_reached) return;
        dust_reached = true;
        const auto target = put(h, sized_open(no::CashValue{5.0}));
        const auto outcome = h.execute_current(command(target));
        const auto* rejected = std::get_if<no::MatchRejectedEvent>(&outcome);
        REQUIRE(rejected);
        CHECK(rejected->reason == no::MatchRejectReason::TermsUnresolved);
        CHECK(h.lots().empty());
    };
    run(dust, setup, {100.0});
    completed(dust);
    CHECK(dust_reached);
}

void uncountable_size_at_first_quote() {
    auto setup = spec("oversized-basis");
    setup.initial_capital = 1e13;
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& h) {
        if (reached) return;
        reached = true;
        const auto early = h.submit(sized_open(no::CashValue{1e13}, no::Side::Long,
                                               no::SizeTime::AtAcceptance));
        CHECK(early.status == no::SubmitStatus::Rejected && !early.handle);
        CHECK(early.reason == no::RequestRejectReason::InvalidQuantity);
        const auto late = put(h, sized_open(no::EquityFraction{1.0}));
        const auto preview = h.inspect_current_execution(command(late));
        CHECK(preview.terms_rejection == no::MatchRejectReason::UnrepresentableQuantity);
        const auto outcome = h.execute_current(command(late));
        const auto* refused = std::get_if<no::MatchRejectedEvent>(&outcome);
        REQUIRE(refused);
        CHECK(refused->reason == no::MatchRejectReason::UnrepresentableQuantity);
        CHECK(h.physical_position().signed_units == 0);
        CHECK(apply(h, put(h, tx(5e10))).opened_units == 5e10);
        const auto turn = h.submit({no::ReverseTo{-5e10}, "turn", ""});
        CHECK(turn.status == no::SubmitStatus::Rejected && !turn.handle);
        CHECK(turn.reason == no::RequestRejectReason::InvalidQuantity);
        CHECK(h.physical_position().signed_units == 5e10);
    };
    run(host, setup, {100.0});
    completed(host);
    CHECK(reached);
}

// With a declared grid, ExplicitUnits keeps the literal quotient and admits
// it only when the quotient already sits on the grid.
void explicit_units_policy_keeps_the_literal_quotient() {
    auto setup = spec("l3-explicit-grid");
    setup.quantity_grid = 1.0;
    for (const double price : {250.0, 300.0}) {
        const bool on_grid = price == 250.0;   // 1000 / 250 == 4, 1000 / 300 is not
        TermsHost host;
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            auto request = sized_open(no::CashValue{1000.0});
            std::get<no::Sized>(request.intent).grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
            const auto outcome = h.execute_current(command(put(h, request)));
            if (on_grid) {
                const auto* applied = std::get_if<no::ExecutionAppliedEvent>(&outcome);
                REQUIRE(applied);
                CHECK(bits(applied->opened_units) == bits(1000.0 / price));
            } else {
                const auto* rejected = std::get_if<no::MatchRejectedEvent>(&outcome);
                REQUIRE(rejected);
                CHECK(rejected->reason == no::MatchRejectReason::InvalidTerms);
                CHECK(h.lots().empty());
            }
        };
        scenario = on_grid ? "explicit units on grid" : "explicit units off grid";
        run(host, setup, {price});
        completed(host);
        CHECK(reached);
    }
}

// --- 4. scope fractions ----------------------------------------------------

no::Request resting_reduce(double units, double stop_price, const char* label) {
    no::Request out = reduce(units, label);
    out.trigger = no::Stop{stop_price};
    return out;
}

void scope_fractions_claim_gross_or_net_of_siblings() {
    struct Row {
        const char* name;
        no::ScopeClaim claim;
        double expected;
    };
    // One 10-unit lot with a live 5-unit sibling reduce bound to the same
    // book: Gross claims 5 (5 + 5 across the two siblings), NetOfSiblings
    // claims half of the unclaimed 5.
    // Kept at the earlier value: no TradingView reading yet.
    for (const Row& row : {Row{"gross sibling claim", no::ScopeClaim::Gross, 5.0},
                           Row{"net-of-siblings claim", no::ScopeClaim::NetOfSiblings, 2.5}}) {
        TermsHost host;
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            (void)apply(h, put(h, tx(10.0, "lot")));
            REQUIRE(h.lots().size() == 1);
            const auto sibling = put(h, resting_reduce(5.0, 1.0, "sibling"));
            (void)sibling;
            const auto applied = apply(h, put(h, fraction_close(0.5, row.claim)));
            CHECK(bits(applied.closed_units) == bits(row.expected));
            CHECK(bits(h.lots().front().qty) == bits(10.0 - row.expected));
        };
        scenario = row.name;
        run(host, spec("l3-scope"), {100.0});
        completed(host);
        CHECK(reached);
    }

    // A partial close, then a further fraction of what is left.
    TermsHost sequential;
    bool sequential_reached = false;
    sequential.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        if (sequential_reached) return;
        sequential_reached = true;
        (void)apply(h, put(h, tx(10.0, "lot")));
        const auto first = apply(h, put(h, fraction_close(0.5, no::ScopeClaim::Gross, "half")));
        CHECK(bits(first.closed_units) == bits(5.0));
        const auto second = apply(h, put(h, fraction_close(0.5, no::ScopeClaim::Gross, "half-again")));
        CHECK(bits(second.closed_units) == bits(2.5));
        CHECK(bits(h.lots().front().qty) == bits(2.5));
    };
    scenario = "partial close then a further fraction";
    run(sequential, spec("l3-sequential"), {100.0});
    completed(sequential);
    CHECK(sequential_reached);
}

void a_later_plan_does_not_reserve_ahead_of_an_earlier_one() {
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        if (reached) return;
        reached = true;
        (void)apply(h, put(h, tx(10.0, "lot")));
        (void)put(h, resting_reduce(2.0, 1.0, "first"));
        auto share = fraction_close(0.2, no::ScopeClaim::Gross, "share");
        share.trigger = no::Stop{1.0};
        (void)put(h, share);
        const auto middle = put(h, fraction_close(1.0, no::ScopeClaim::NetOfSiblings));
        (void)put(h, resting_reduce(4.0, 1.0, "last"));
        const auto applied = apply(h, middle);
        // Derived from rule 10 (machine play); no TradingView reading
        CHECK(applied.closed_units == 6.0);
    };
    scenario = "claims follow placement, not match order";
    run(host, spec("claim-order"), {100.0});
    completed(host);
    CHECK(reached);
}

void repricing_does_not_resize_an_earlier_share() {
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& h) {
        if (reached) return;
        reached = true;
        (void)apply(h, put(h, tx(10.0, "lot")));
        const auto first = put(h, resting_reduce(2.0, 1.0, "first"));
        auto half = fraction_close(0.5, no::ScopeClaim::NetOfSiblings, "half");
        half.trigger = no::Stop{1.0};
        (void)put(h, half);
        const auto last = put(h, fraction_close(1.0, no::ScopeClaim::NetOfSiblings));
        const auto preview = h.inspect_current_execution(command(last));
        REQUIRE(preview.settlement_readiness == ex::Status::Applied);
        // Derived from rule 10 and rule 11 (machine play); no TradingView reading
        // The first two plans take 2 and half of 10. Moving the first
        // price to the back of the queue still leaves 3 for the last.
        CHECK(preview.account.closed_units == 3.0);
        no::ReplaceOptions options;
        options.keep_handle = true;
        const auto changed = h.replace(first, resting_reduce(2.0, 2.0, "first"), options);
        REQUIRE(changed.status == no::ReplaceStatus::Replaced && changed.successor == first);
        CHECK(apply(h, last).closed_units == 3.0);
    };
    scenario = "price priority does not set the share basis";
    run(host, spec("claim-reprice"), {100.0});
    completed(host);
    CHECK(reached);
}

void a_small_share_reserves_one_step() {
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& h) {
        if (reached) return;
        reached = true;
        (void)apply(h, put(h, tx(10.0, "lot")));
        auto small = fraction_close(0.01, no::ScopeClaim::Gross, "small");
        small.trigger = no::Stop{1.0};
        (void)put(h, small);
        const auto last = put(h, fraction_close(1.0, no::ScopeClaim::NetOfSiblings));
        // rules :116. expectation corrected: 10 -> 9, because even a
        // 1% share claims one step before the next sibling is sized.
        CHECK(apply(h, last).closed_units == 9.0);
    };
    scenario = "a percent share below one step reserves one step";
    auto setup = spec("claim-step");
    setup.quantity_grid = 1.0;
    run(host, setup, {100.0});
    completed(host);
    CHECK(reached);
}

// A sibling's claim leaves whole steps: 1 less 0.8 is two steps of 0.1 and
// 1 less 0.9 is one, although neither binary difference is.
void a_net_share_keeps_every_step_left() {
    for (const auto& [claimed, left] : {std::pair{0.8, 0.2}, std::pair{0.9, 0.1}}) {
        TermsHost host;
        bool reached = false;
        host.calculation = [&, claimed = claimed, left = left](Host& h) {
            if (reached) return;
            reached = true;
            (void)apply(h, put(h, tx(1.0, "lot")));
            (void)put(h, resting_reduce(claimed, 1.0, "sibling"));
            const auto last = put(h, fraction_close(1.0, no::ScopeClaim::NetOfSiblings));
            // Derived from rule 10: the plan takes what earlier plans leave.
            CHECK(apply(h, last).closed_units == left);
        };
        scenario = "a net share takes every step its sibling leaves";
        auto setup = spec("claim-left");
        setup.quantity_grid = 0.1;
        run(host, setup, {100.0});
        completed(host);
        CHECK(reached);
    }
}

void a_rounded_zero_does_not_block_another_plan() {
    TermsHost host;
    bool reached = false;
    host.calculation = [&](Host& h) {
        if (reached) return;
        reached = true;
        (void)apply(h, put(h, tx(0.25, "lot")));
        auto tiny = fraction_close(std::numeric_limits<double>::denorm_min(),
                                   no::ScopeClaim::Gross, "tiny");
        tiny.trigger = no::Stop{1.0};
        (void)put(h, tiny);
        const auto next = put(h, fraction_close(1.0, no::ScopeClaim::NetOfSiblings));
        const auto preview = h.inspect_current_execution(command(next));
        REQUIRE(preview.settlement_readiness == ex::Status::Applied);
        // Kept at the earlier value: no TradingView reading yet.
        CHECK(preview.account.closed_units == 0.25);
        (void)put(h, resting_reduce(0.125, 2.0, "later"));
        // Derived from rule 10 (machine play); no TradingView reading
        CHECK(apply(h, next).closed_units == preview.account.closed_units);
    };
    scenario = "an underflowing share leaves the next close executable";
    run(host, spec("claim-underflow"), {100.0});
    completed(host);
    CHECK(reached);
}

// ScopeBasis::AtAcceptance freezes the SIZE of the bound scope when the
// request is accepted -- the placement-time live basis -- instead of reading
// the scope again at the candidate.
void the_scope_basis_chooses_when_the_scope_is_measured() {
    struct Row {
        const char* name;
        no::ScopeBasis basis;
        double first;
        double second;
    };
    // Two 50 % siblings accepted against one 10-unit lot and executed in turn.
    // AtMatch re-reads what is LEFT (10 then 5); AtAcceptance keeps the
    // placement basis for both, so they claim 5 + 5 and together flatten it.
    for (const Row& row : {Row{"at-match siblings", no::ScopeBasis::AtMatch, 5.0, 2.5},
                           Row{"at-acceptance siblings", no::ScopeBasis::AtAcceptance, 5.0, 5.0}}) {
        TermsHost host;
        bool reached = false;
        const no::ScopeBasis basis = row.basis;
        const double first_units = row.first;
        const double second_units = row.second;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            (void)apply(h, put(h, tx(10.0, "lot")));
            REQUIRE(h.lots().size() == 1);
            const auto a = put(h, fraction_close(0.5, no::ScopeClaim::Gross, "half-1", basis));
            const auto b = put(h, fraction_close(0.5, no::ScopeClaim::Gross, "half-2", basis));
            const auto first = apply(h, a);
            CHECK(bits(first.closed_units) == bits(first_units));
            const auto second = apply(h, b);
            CHECK(bits(second.closed_units) == bits(second_units));
        };
        scenario = row.name;
        run(host, spec("l3-scope-basis"), {100.0});
        completed(host);
        CHECK(reached);
        // AtAcceptance's two halves flatten the lot; AtMatch leaves 2.5.
        CHECK(host.lots().size() == (basis == no::ScopeBasis::AtAcceptance ? 0u : 1u));
    }

    // NetOfSiblings subtracts the live sibling claims from the FROZEN basis.
    // One 10-unit lot, a live 5-unit resting sibling, then a 50 % fraction.
    // Kept at the earlier value: no TradingView reading yet.
    for (const Row& row : {Row{"at-acceptance gross claim", no::ScopeBasis::AtAcceptance, 5.0, 0.0},
                           Row{"at-acceptance net claim", no::ScopeBasis::AtAcceptance, 2.5, 0.0}}) {
        const bool net = row.first == 2.5;
        TermsHost host;
        bool reached = false;
        const double expected = row.first;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            (void)apply(h, put(h, tx(10.0, "lot")));
            (void)put(h, resting_reduce(5.0, 1.0, "sibling"));
            const auto applied = apply(h, put(h, fraction_close(
                0.5, net ? no::ScopeClaim::NetOfSiblings : no::ScopeClaim::Gross,
                "fraction", no::ScopeBasis::AtAcceptance)));
            CHECK(bits(applied.closed_units) == bits(expected));
        };
        scenario = row.name;
        run(host, spec("l3-scope-basis-net"), {100.0});
        completed(host);
        CHECK(reached);
    }

    // A partial close between acceptance and the candidate, one basis per run
    // so neither fraction can consume the other's scope: AtMatch halves the
    // eight that survived, AtAcceptance halves the ten that were live at
    // placement.
    for (const Row& row : {Row{"partial close, at-match", no::ScopeBasis::AtMatch, 4.0, 4.0},
                           Row{"partial close, at-acceptance",
                               no::ScopeBasis::AtAcceptance, 5.0, 3.0}}) {
        TermsHost partial;
        bool partial_reached = false;
        const no::ScopeBasis basis = row.basis;
        const double closed = row.first;
        const double left = row.second;
        partial.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (partial_reached) return;
            partial_reached = true;
            (void)apply(h, put(h, tx(10.0, "lot")));
            const auto half = put(h, fraction_close(0.5, no::ScopeClaim::Gross, "half", basis));
            (void)apply(h, put(h, reduce(2.0, "partial")));
            CHECK(bits(h.lots().front().qty) == bits(8.0));
            const auto applied = apply(h, half);
            CHECK(bits(applied.closed_units) == bits(closed));
            CHECK(bits(h.lots().front().qty) == bits(left));
        };
        scenario = row.name;
        run(partial, spec("l3-scope-partial"), {100.0});
        completed(partial);
        CHECK(partial_reached);
    }

    // A replacement is a new command: the successor re-freezes against its own
    // acceptance rather than inheriting the predecessor's basis.
    TermsHost replaced;
    bool replaced_reached = false;
    replaced.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        if (replaced_reached) return;
        replaced_reached = true;
        (void)apply(h, put(h, tx(10.0, "lot")));
        const auto original = put(h, fraction_close(0.5, no::ScopeClaim::Gross, "frozen",
                                                    no::ScopeBasis::AtAcceptance));
        (void)apply(h, put(h, reduce(2.0, "partial")));
        const auto result = h.replace(original,
            fraction_close(0.5, no::ScopeClaim::Gross, "refrozen",
                           no::ScopeBasis::AtAcceptance));
        REQUIRE(result.status == no::ReplaceStatus::Replaced);
        REQUIRE(result.successor.has_value());
        const auto applied = apply(h, *result.successor);
        // Half of the EIGHT that were live when the successor was accepted.
        CHECK(bits(applied.closed_units) == bits(4.0));
        CHECK(bits(h.lots().front().qty) == bits(4.0));
    };
    scenario = "a replacement re-freezes the scope";
    run(replaced, spec("l3-scope-replace"), {100.0});
    completed(replaced);
    CHECK(replaced_reached);

    // The arithmetic is one multiplication, scope * fraction. A percent-spelled
    // caller converts percent -> fraction itself: the kernel never divides by
    // 100, because scope * percent / 100 is a different binary64 value.
    const double scope = 698554.2358392038;
    // derived from rule 18 and the 1e-8 unit
    constexpr double booked = 69'855'423'583'920 * 1e-8;
    CHECK(bits(scope * 50.0 / 100.0) != bits(scope * (50.0 / 100.0)));
    TermsHost exact;
    bool exact_reached = false;
    exact.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        if (exact_reached) return;
        exact_reached = true;
        (void)apply(h, put(h, tx(scope, "lot")));
        // derived from rule 18 and the 1e-8 unit
        CHECK(bits(h.physical_position().signed_units) == bits(booked));
        const auto applied = apply(h, put(h, fraction_close(0.5, no::ScopeClaim::Gross, "half")));
        CHECK(bits(applied.closed_units) == bits(booked * 0.5));
        CHECK(bits(applied.closed_units) != bits(scope * 50.0 / 100.0));
    };
    scenario = "scope * fraction is one multiplication";
    auto big = spec("l3-scope-exact");
    big.initial_capital = 1e12;
    run(exact, big, {100.0});
    completed(exact);
    CHECK(exact_reached);
}

void a_pending_parent_defers_the_fraction_until_the_parent_fills() {
    auto setup = spec("l3-bracket");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    TermsHost host;
    std::vector<double> closed;
    int calculations = 0;
    std::optional<no::RequestHandle> child;
    host.notification = [&](Host&, const no::ExecutionAppliedEvent& event) {
        if (event.request().label == "bracket-child") closed.push_back(event.closed_units);
    };
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        ++calculations;
        if (calculations == 1) {
            const auto parent = put(h, tx(10.0, "bracket-parent"));
            auto request = fraction_close(0.5, no::ScopeClaim::Gross, "bracket-child");
            request.owner = no::WaitForApplied{parent};
            child = put(h, request);
            // Before the parent fills the child has no scope at all.
            const auto outcome = h.execute_current(command(*child));
            const auto* refusal = std::get_if<NativeCurrentRefusal>(&outcome);
            REQUIRE(refusal);
            CHECK(*refusal == NativeCurrentRefusal::UnreadyOwner);
            CHECK(closed.empty());
        }
    };
    run(host, setup, {100.0, 100.0, 100.0});
    completed(host);
    scenario = "bracket child resolves after the parent fill";
    REQUIRE(closed.size() == 1);
    CHECK(bits(closed.front()) == bits(5.0));
    CHECK(host.lots().size() == 1);
    CHECK(bits(host.lots().front().qty) == bits(5.0));
}

void book_claims_belong_to_one_position() {
    struct ClaimHost : TermsHost {
        double claimed(const no::RequestHandle& handle, std::int64_t cycle, no::Side side) {
            auto& consumer = as_native_consumer(execution_consumer());
            const auto* row = consumer.requests_.find_live(handle);
            REQUIRE(row);
            auto candidate = *row;
            no::BookClose book;
            book.cycle = cycle;
            book.side = side;
            candidate.authority = book;
            const auto left = consumer.unclaimed_units(*this, candidate, position_qty_, position_qty_);
            REQUIRE(left);
            return position_qty_ - *left;
        }
    } host;
    host.calculation = [&](Host& h) {
        (void)apply(h, put(h, tx(8.0)));
        (void)put(h, resting_reduce(2.0, 1.0, "sibling"));
        const auto target = put(h, fraction_close(0.5, no::ScopeClaim::NetOfSiblings));
        // Derived from rule 10 and rule 15 (machine play); no TradingView reading
        CHECK(host.claimed(target, h.cycle(), no::Side::Long) == 2.0);
        CHECK(host.claimed(target, h.cycle() + 1, no::Side::Long) == 0.0);
        CHECK(host.claimed(target, h.cycle(), no::Side::Short) == 0.0);
    };
    run(host, spec("book-claims"), {100.0});
    completed(host);
    CHECK(host.calculations == 1);
}

void waiting_fraction_at_acceptance() {
    struct WaitingHost : TermsHost {
        double frozen(const no::RequestHandle& child) {
            auto& consumer = as_native_consumer(execution_consumer());
            const auto* live = consumer.requests_.find_live(child);
            REQUIRE(live && live->sizing_scope);
            return *live->sizing_scope;
        }
    } host;
    host.calculation = [&](Host& h) {
        (void)apply(h, put(h, tx(8.0, "held")));
        const auto parent = put(h, tx(4.0, "pending"));
        for (auto scope : {no::NativeArmScope::OwnerLot, no::NativeArmScope::Book}) {
            auto child = fraction_close(0.5, no::ScopeClaim::Gross, "half",
                                        no::ScopeBasis::AtAcceptance);
            no::WaitForApplied owner{parent};
            owner.scope = scope;
            child.owner = owner;
            const auto handle = put(h, child);
            // This is the native acceptance basis, not the eventual fill.
            // Kept at the earlier value: no TradingView reading yet.
            CHECK(host.frozen(handle) == 8.0);
        }
    };
    auto setup = spec("waiting-fraction");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    run(host, setup, {100.0});
    completed(host);
    CHECK(host.calculations == 1);
}

// --- 5. adapter neutrality --------------------------------------------------

bool names_identifier(const std::string& text, const std::string& name) {
    for (std::size_t at = text.find(name); at != std::string::npos;
         at = text.find(name, at + 1)) {
        const auto word = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                || (c >= '0' && c <= '9') || c == '_';
        };
        const bool left = at > 0 && word(text[at - 1]);
        const std::size_t after = at + name.size();
        const bool right = after < text.size() && word(text[after]);
        if (!left && !right) return true;
    }
    return false;
}

// H2-11: exempt only the body of the kernel archive field dispatcher, never
// the surrounding source translation unit. Comments/literals cannot extend
// the exemption past the dispatcher's actual closing brace.
std::optional<std::string> without_payload_dispatcher(const std::string& text) {
    const std::string signature = "void payload_fields(Archive& a, T& v)";
    const auto function = text.find(signature);
    if (function == std::string::npos
            || text.find(signature, function + signature.size()) != std::string::npos) {
        return std::nullopt;
    }
    const auto open = text.find_first_not_of(" \t\r\n", function + signature.size());
    if (open == std::string::npos || text[open] != '{') return std::nullopt;
    std::size_t depth = 0;
    for (std::size_t at = open; at < text.size(); ++at) {
        if (text.compare(at, 2, "//") == 0) {
            at = text.find('\n', at + 2);
            if (at == std::string::npos) return std::nullopt;
            continue;
        }
        if (text.compare(at, 2, "/*") == 0) {
            at = text.find("*/", at + 2);
            if (at == std::string::npos) return std::nullopt;
            ++at;
            continue;
        }
        if (text.compare(at, 2, "R\"") == 0) {
            const auto delimiter_end = text.find('(', at + 2);
            if (delimiter_end == std::string::npos || delimiter_end - (at + 2) > 16) {
                return std::nullopt;
            }
            const auto ending = ")" + text.substr(at + 2, delimiter_end - (at + 2)) + "\"";
            const auto close = text.find(ending, delimiter_end + 1);
            if (close == std::string::npos) return std::nullopt;
            at = close + ending.size() - 1;
            continue;
        }
        if (text[at] == '"' || text[at] == '\'') {
            const char quote = text[at];
            bool closed = false;
            while (++at < text.size()) {
                if (text[at] == '\\') {
                    ++at;
                } else if (text[at] == quote) {
                    closed = true;
                    break;
                }
            }
            if (!closed) return std::nullopt;
            continue;
        }
        if (text[at] == '{') ++depth;
        if (text[at] == '}' && --depth == 0) {
            return text.substr(0, open) + "{}\n" + text.substr(at + 1);
        }
    }
    return std::nullopt;
}

void the_codec_exception_stops_at_the_dispatcher_body() {
    const std::string codec = R"fixture(template<class Archive, class T>
void payload_fields(Archive& a, T& v) {
    // A comment brace } cannot end the body.
    /* Nor can { or } inside a block comment. */
    const char* quoted = "}";
    const char* raw = R"tag({)tag";
    if (true) { a(ScopeFraction{}, ScopeClaim{}, ScopeBasis{}, ReductionSize{}); }
}
)fixture";
    const char* names[] = {"ScopeFraction", "ScopeClaim", "ScopeBasis", "ReductionSize"};
    const auto outside = without_payload_dispatcher(codec);
    REQUIRE(outside.has_value());
    for (const char* name : names) {
        CHECK(!names_identifier(*outside, name));
        const auto before = without_payload_dispatcher(
            std::string("using leaked = ") + name + ";\n" + codec);
        const auto after = without_payload_dispatcher(
            codec + "void lower() { " + name + " leaked; }\n");
        REQUIRE(before.has_value());
        REQUIRE(after.has_value());
        CHECK(names_identifier(*before, name));
        CHECK(names_identifier(*after, name));
    }
    CHECK(!without_payload_dispatcher("void payload_fields(Archive& a, T& v);").has_value());
    CHECK(!without_payload_dispatcher(codec + codec).has_value());
    CHECK(!without_payload_dispatcher(codec.substr(0, codec.size() - 2)).has_value());
}

// R5 R2 retired the first half of this witness: the Pine adapter now emits
// native_order::Sized for its declaration-level default quantity, so the
// source layer does name the SIZING basis (Sized, CashValue, EquityFraction,
// SizeTime, SizePrice) at exactly those sites, and tests/
// test_adapter_sizing_relower.cpp is the positive witness for it.
//
// The REDUCTION basis is unchanged and still source-free: ScopeFraction
// resolves units = scope * fraction, which is not TradingView's
// scope * percent / 100, so a percentage exit keeps its host-resolved
// quantity. This half of the witness therefore stands, and it is what makes
// that ruling visible if anyone ever lowers a percentage exit onto it.
// --- 10. the sizing preview is the acceptance arithmetic, as a pure query ---
//
// R5 N11: a host may ask the kernel what a Sized basis resolves to at a given
// price, equity and FX before it submits anything. The answer is the function
// the kernel itself runs at the call, so a host that
// gates a command on its quantity -- an affordability check, a sibling
// reservation -- never needs a copy of the conversion. It moves nothing.
void the_sizing_preview_is_the_acceptance_arithmetic() {
    {
        auto ticket = spec("ticket-budget", 0.90);
        ticket.quantity_grid = 1.0;
        TermsHost preview;
        REQUIRE(preview.configure_native(ticket).status == NativeSetupStatus::Applied);
        no::Sized order;
        order.basis = no::EquityFraction{1};
        order.reserve_percent_fee = true;
        // The money is rounded before the fee comes off, not after. 1 - 0.90 is a
        // hair below 0.10 in doubles, so it can't buy one whole unit; 0.11 can.
        CHECK(!preview.native_sized_units(order, 0.10, 1, 1));
        CHECK(preview.native_sized_units(order, 0.10, 1.01, 1) == 1);
        CHECK(!preview.native_sized_units(order, 0.10, 0.99, 1));
        // A cash amount or a share without a reserve spends the full 1.
        order.reserve_percent_fee = false;
        CHECK(preview.native_sized_units(order, 0.10, 1, 1) == 10);
        order.basis = no::CashValue{1};
        order.reserve_percent_fee = true;
        CHECK(preview.native_sized_units(order, 0.10, 1, 1) == 10);
    }
    auto setup = spec("n11-preview");
    setup.fee_kind = NativeFeeKind::Percent;
    setup.fee_value = 0.1;                 // 0.1 %, exactly as the run charges it
    setup.quantity_grid = 1.0;

    no::Sized cash;
    cash.basis = no::CashValue{5000.0};
    cash.reserve_percent_fee = true;
    cash.grid_policy = no::ExecutionGridPolicy::ExplicitUnits;

    // Unconfigured: no run spec, no answer.
    TermsHost host;
    CHECK(!host.native_sized_units(cash, 100.0, 10000.0, 1.0).has_value());

    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const auto hash_before = host.native_continuation_hash();
    const auto events_before = host.native_events(0).size();

    // rules :206. Only equity sizing reserves the fee, even with the
    // reserve option set. Cash sizing spends the full 5000.
    const auto raw = host.native_sized_units(cash, 100.0, 10000.0, 1.0);
    REQUIRE(raw.has_value());
    // expectation corrected: 49.95004995004995 -> 50, because the basis is cash.
    CHECK(bits(*raw) == bits(hand_units(5000.0, 100.0, 1.0, 1.0)));
    // SnapToGrid floors it exactly as the call would.
    no::Sized snapped = cash;
    snapped.grid_policy = no::ExecutionGridPolicy::SnapToGrid;
    const auto floored = host.native_sized_units(snapped, 100.0, 10000.0, 1.0);
    REQUIRE(floored.has_value());
    CHECK(bits(*floored) == bits(hand_floor(*raw, 1.0)));
    // rules :206-207. expectation corrected: 49 -> 50, because the quotient is an exact step.
    CHECK(bits(*floored) == bits(50.0));
    // An equity fraction converts fraction * the equity the caller supplies,
    // and the FX rate scales the denominator.
    no::Sized half;
    half.basis = no::EquityFraction{0.5};
    half.grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
    // The same budget as a share of equity reserves the percent fee.
    // Keep a non-integral quotient to distinguish the two grid policies.
    half.reserve_percent_fee = true;
    const auto reserved = host.native_sized_units(half, 100.0, 10000.0, 1.0);
    REQUIRE(reserved.has_value());
    CHECK(bits(*reserved) == bits(5000.0 / 100.1));
    // Derived: rule 18b. FX scales the fee-inclusive unit price before division.
    const auto reserved_fx = host.native_sized_units(half, 100.0, 10000.0, 2.0);
    REQUIRE(reserved_fx.has_value());
    CHECK(bits(*reserved_fx) == bits(5000.0 / (100.1 * 2.0)));
    auto whole = half;
    whole.grid_policy = no::ExecutionGridPolicy::SnapToGrid;
    const auto reserved_whole = host.native_sized_units(whole, 100.0, 10000.0, 1.0);
    REQUIRE(reserved_whole.has_value());
    CHECK(bits(*reserved_whole) == bits(49.0));
    half.reserve_percent_fee = false;
    const auto fraction = host.native_sized_units(half, 100.0, 10000.0, 1.0);
    REQUIRE(fraction.has_value());
    CHECK(bits(*fraction) == bits(hand_units(0.5 * 10000.0, 100.0, 1.0, 1.0)));
    const auto converted = host.native_sized_units(half, 100.0, 10000.0, 2.0);
    REQUIRE(converted.has_value());
    CHECK(bits(*converted) == bits(hand_units(0.5 * 10000.0, 100.0, 1.0, 2.0)));
    // Unresolvable inputs answer nullopt exactly as acceptance refuses them: a
    // non-positive money, a non-positive denominator, a below-one-step
    // quotient under SnapToGrid.
    no::Sized empty;
    empty.basis = no::CashValue{0.0};
    CHECK(!host.native_sized_units(empty, 100.0, 10000.0, 1.0).has_value());
    CHECK(!host.native_sized_units(cash, 0.0, 10000.0, 1.0).has_value());
    no::Sized dust;
    dust.basis = no::CashValue{50.0};      // half a one-unit step
    CHECK(!host.native_sized_units(dust, 100.0, 10000.0, 1.0).has_value());
    // The query moved nothing.
    CHECK(host.native_continuation_hash() == hash_before);
    CHECK(host.native_events(0).size() == events_before);

    // End to end: an accepted Sized{AtAcceptance} books exactly the number the
    // preview gave at the price the kernel froze, on a fresh host of its own.
    TermsHost booked;
    const auto applied = open_once(
        booked, setup,
        sized_open(no::CashValue{5000.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                   /*reserve_fee=*/true),
        {100.0});
    CHECK(bits(applied.opened_units) == bits(*floored));
    // rules :206. expectation corrected: 49 -> 50, because cash books the full quotient too.
    CHECK(bits(applied.opened_units) == bits(50.0));
    std::printf("  [preview] raw=%.17g floored=%.17g booked=%.17g\n",
                *raw, *floored, applied.opened_units);
}

void the_source_layer_never_names_the_scope_reduction_bases() {
#ifdef PINEFORGE_SOURCE_LAYER_FILES
    std::vector<std::string> paths;
    {
        std::string joined = PINEFORGE_SOURCE_LAYER_FILES;
        std::size_t start = 0;
        while (start <= joined.size()) {
            const std::size_t at = joined.find('|', start);
            const std::string piece = joined.substr(
                start, at == std::string::npos ? std::string::npos : at - start);
            if (!piece.empty()) paths.push_back(piece);
            if (at == std::string::npos) break;
            start = at + 1;
        }
    }
    // A vacuous pass would be worse than a failure.
    REQUIRE(paths.size() >= 4);
    const char* names[] = {"ScopeFraction", "ScopeClaim", "ScopeBasis",
                           "ReductionSize"};
    const std::string codec_suffix = "/src/source/exit_scratch_versions_production.cpp";
    std::size_t codec_files = 0;
    for (const auto& path : paths) {
        const bool codec = path.size() >= codec_suffix.size()
            && path.compare(path.size() - codec_suffix.size(),
                            codec_suffix.size(), codec_suffix) == 0;
        std::ifstream input(path);
        REQUIRE(input.good());
        std::ostringstream buffer;
        buffer << input.rdbuf();
        const std::string text = buffer.str();
        CHECK(!text.empty());
        std::string inspected = text;
        if (codec) {
            ++codec_files;
            const auto outside = without_payload_dispatcher(text);
            REQUIRE(outside.has_value());
            inspected = *outside;
        }
        for (const char* name : names) {
            const bool found = names_identifier(inspected, name);
            if (found) std::printf("  adapter names %s in %s\n", name, path.c_str());
            CHECK(!found);
        }
    }
    CHECK(codec_files == 1);
#else
    std::printf("  PINEFORGE_SOURCE_LAYER_FILES is undefined\n");
    CHECK(false);
#endif
}

}  // namespace

int main() {
    test("differential Sized vs hand-resolved HostSized",
         differential_sized_matches_hand_resolved_host_sized);
    test("percent fee reserve is a percent", the_percent_fee_reserve_is_spelled_in_percent);
    test("grid floor never lands above the quotient",
         the_grid_floor_never_lands_above_the_quotient);
    test("cash value and sizing point", cash_value_units_are_exact_and_the_sizing_point_matters);
    test("the signal price marks the book at the match", the_signal_price_marks_the_book_at_the_match);
    test("invalid bases and unrepresentable dust",
         invalid_bases_are_rejected_and_dust_is_unresolved);
    test("explicit units grid policy", explicit_units_policy_keeps_the_literal_quotient);
    test("uncountable size at first quote", uncountable_size_at_first_quote);
    test("scope fraction gross and net of siblings",
         scope_fractions_claim_gross_or_net_of_siblings);
    test("only earlier plans reserve units", a_later_plan_does_not_reserve_ahead_of_an_earlier_one);
    test("share before and after a reprice", repricing_does_not_resize_an_earlier_share);
    test("a share below one step", a_small_share_reserves_one_step);
    test("every step a sibling leaves", a_net_share_keeps_every_step_left);
    test("a share that rounds to zero", a_rounded_zero_does_not_block_another_plan);
    test("scope basis chooses when the scope is measured",
         the_scope_basis_chooses_when_the_scope_is_measured);
    test("pending bracket parent", a_pending_parent_defers_the_fraction_until_the_parent_fills);
    test("book claims on one position", book_claims_belong_to_one_position);
    test("waiting fraction at acceptance", waiting_fraction_at_acceptance);
    test("sizing preview is the acceptance arithmetic",
         the_sizing_preview_is_the_acceptance_arithmetic);
    test("codec exception is confined to payload_fields",
         the_codec_exception_stops_at_the_dispatcher_body);
    test("adapter reduction neutrality",
         the_source_layer_never_names_the_scope_reduction_bases);
    std::printf("R5 L3 sizing bases: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
