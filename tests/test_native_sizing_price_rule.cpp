// R5 L3b: the generic sizing-price rule, placement-time sizing and the
// reversal shapes a kernel-sized opening may name.
//
// Every scenario drives NativeStrategyHost only. The harness is the R5 R2
// differential's: both halves run on the same account, instrument and bars,
// and every number is pinned bit for bit rather than compared with a
// tolerance.
#include "native_terms_fixture.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>
#include <variant>
#include <vector>

using namespace r4_test;
using namespace r4_terms;

static_assert(static_cast<int>(no::SizePrice::Resolved) == 0);
static_assert(static_cast<int>(no::SizePrice::Signal) == 1);
static_assert(std::is_same_v<decltype(no::Sized{}.price), no::SizePrice>);

namespace {

// The half-up money grid a source layer applies to a price before it becomes
// a sizing price. This is the control arithmetic, written independently of
// the kernel's own grid_round_half_up.
double nearest_tick(double value, double tick) {
    if (!std::isfinite(value) || !(tick > 0.0)) return value;
    return std::floor(value / tick + 0.5) * tick;
}

// Scaling a binary64 quotient can land just below an exact step, so floor would lose one unit.
// expectation corrected: a count times 1e-8 -> the count divided by 1e8, because a size
// "reads as the `double` next to its decimal" (docs/pages/native-engine.md, "How the
// account reckons").
double whole_units(double quotient) {
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, quotient,
                                      std::chars_format::fixed);
    if (result.ec != std::errc{}) throw std::runtime_error("cannot spell sizing quotient");
    std::string digits(buffer, result.ptr);
    const auto point = digits.find('.');
    if (point == std::string::npos) {
        digits.append(8, '0');
    } else {
        digits.erase(point, 1);
        digits.resize(point + 8, '0');
    }
    return static_cast<double>(std::stoull(digits)) / 1e8;
}

no::Request sized_open(no::SizeBasis basis, no::Side side, no::SizeTime time,
                       no::SizePrice price, const char* label,
                       bool reserve_fee = false) {
    no::Sized sized;
    sized.side = side;
    sized.basis = basis;
    sized.time = time;
    sized.price = price;
    sized.reserve_percent_fee = reserve_fee;
    no::Request out;
    out.intent = sized;
    out.label = label;
    return out;
}

// One opening per run, executed through the guarded current-execution target
// on the first calculation. Same shape as the L3 sizing-bases harness.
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
    if (!applied) {
        ++failures;
        std::printf("FAIL %s: nothing applied\n", scenario);
        return {};
    }
    return *applied;
}

// A run on the instrument price grid: HalfUp quantized fills on a one-cent
// tick, which is what {Signal, HalfUp} sizes against.
NativeRunSpec gridded(const char* key, double tick = 0.01,
                      std::uint32_t slippage_ticks = 0) {
    auto setup = spec(key);
    setup.initial_capital = 100000.0;
    setup.price_tick = tick;
    setup.slippage_ticks = slippage_ticks;
    setup.price_grid = NativePriceGrid::QuantizeFills;
    setup.grid_rounding = NativeGridRounding::HalfUp;
    return setup;
}

// ===========================================================================
// 1. SizePrice: which price the basis converts at.
// ===========================================================================

// 2500.70 is not 250070 * 0.01 in binary64: the decimal literal a feed carries
// is one ulp away from the tick ladder. Resolved divides by the raw price,
// Signal divides by the price the expected market fill lands on.
void the_signal_rule_sizes_against_the_expected_fill_price() {
    const double c = 2500.70;
    const double tick = 0.01;
    scenario = "off-grid signal close";
    const double price = nearest_tick(c, tick);
    CHECK(bits(price) != bits(c));

    struct Row { double cash, close, resolved, signal; };
    // At c itself the last bit moves no whole step of a size. Four tenths of a
    // tick above it do: 5000 / 2500.704 is 1.99943695, 5000 / 2500.70 is 1.99944015.
    // The close's own amount buys one unit either way.
    // expectation corrected: 0.99999999 -> 1 for that amount, because a quotient that misses a
    // whole count by its last bits alone is that count (docs/pages/native-engine.md, "Sizing
    // without a host override").
    for (const Row& row : {Row{5000.0, c, whole_units(5000.0 / c), whole_units(5000.0 / price)},
                           Row{5000.0, 2500.704, whole_units(5000.0 / 2500.704), whole_units(5000.0 / price)},
                           Row{c, c, 1.0, 1.0}}) {
        TermsHost resolved;
        const auto resolved_applied = open_once(
            resolved, gridded("l3b-price-resolved"),
            sized_open(no::CashValue{row.cash}, no::Side::Long, no::SizeTime::AtAcceptance,
                       no::SizePrice::Resolved, "resolved"),
            {row.close});
        TermsHost signal;
        const auto signal_applied = open_once(
            signal, gridded("l3b-price-signal"),
            sized_open(no::CashValue{row.cash}, no::Side::Long, no::SizeTime::AtAcceptance,
                       no::SizePrice::Signal, "signal"),
            {row.close});

        std::printf("  [off-grid close] cash=%.17g resolved=%.17g signal=%.17g\n",
                    row.cash, resolved_applied.opened_units, signal_applied.opened_units);
        CHECK(bits(resolved_applied.resolved_price) == bits(price));
        CHECK(bits(signal_applied.resolved_price) == bits(price));
        CHECK(bits(resolved_applied.opened_units) == bits(row.resolved));
        CHECK(bits(signal_applied.opened_units) == bits(row.signal));
    }

    // On a price that is already on the grid the two rules coincide exactly.
    TermsHost on_grid_resolved;
    const auto a = open_once(
        on_grid_resolved, gridded("l3b-price-on-grid-a"),
        sized_open(no::CashValue{5000.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                   no::SizePrice::Resolved, "resolved"),
        {125.0});
    TermsHost on_grid_signal;
    const auto b = open_once(
        on_grid_signal, gridded("l3b-price-on-grid-b"),
        sized_open(no::CashValue{5000.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                   no::SizePrice::Signal, "signal"),
        {125.0});
    scenario = "on-grid signal close";
    CHECK(bits(nearest_tick(125.0, tick)) == bits(125.0));
    CHECK(bits(a.opened_units) == bits(b.opened_units));
}

// The slippage half of the rule: the signal price is the expected market fill,
// so it moves adversely for the request's own side.
void the_signal_price_carries_the_run_slippage_on_the_requests_side() {
    const double c = 100.0;
    const double tick = 0.01;
    const std::uint32_t ticks = 3;

    struct Row { const char* name; no::Side side; double sign; };
    for (const Row& row : {Row{"long pays up", no::Side::Long, 1.0},
                           Row{"short sells down", no::Side::Short, -1.0}}) {
        TermsHost host;
        const auto applied = open_once(
            host, gridded("l3b-price-slip", tick, ticks),
            sized_open(no::CashValue{5000.0}, row.side, no::SizeTime::AtAcceptance,
                       no::SizePrice::Signal, "signal"),
            {c});
        scenario = row.name;
        const double expected_price = (std::floor(c / tick + 0.5) + row.sign * ticks) * tick;
        std::printf("  [%s] price=%.17g units=%.17g\n", row.name, expected_price,
                    std::abs(applied.opened_units));
        // expectation corrected: long 49.985004498650405 -> 49.98500449, because rule 18c cuts the magnitude after 18a adds three ticks.
        // expectation corrected: short 50.015004501350404 -> 50.01500450, because rule 18c cuts the magnitude after 18a subtracts three ticks.
        CHECK(bits(std::abs(applied.opened_units)) == bits(whole_units(5000.0 / expected_price)));
    }

    // Without a declared price grid the signal price is the unrounded
    // slippage-adjusted decision price.
    auto ungridded = spec("l3b-price-ungridded");
    ungridded.initial_capital = 100000.0;
    ungridded.price_tick = tick;
    ungridded.slippage_ticks = ticks;
    ungridded.price_grid = NativePriceGrid::None;
    const double slip = static_cast<double>(ticks) * tick;
    // A fractional tick tells the raw close plus slip from the nearest tick plus slip.
    struct Quote { no::SizePrice rule; double close, price; };
    for (const Quote& quote : {Quote{no::SizePrice::Signal, 2500.70, 2500.70 + slip},
                               Quote{no::SizePrice::Signal, 2500.704, 2500.704 + slip},
                               Quote{no::SizePrice::SignalOnTick, 2500.704, 250073 * tick}}) {
        TermsHost host;
        const auto applied = open_once(
            host, ungridded,
            sized_open(no::CashValue{5000.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                       quote.rule, "signal"),
            {quote.close});
        scenario = "no price grid leaves the signal price unrounded";
        // expectation corrected: 5000 / 2500.73 -> 5000 / 2500.734 for Signal at a close of 2500.704,
        // because it starts on the price of the moment as it stands (docs/pages/native-engine.md,
        // "The sizing price", and 1.16.0).
        CHECK(bits(applied.opened_units) == bits(whole_units(5000.0 / quote.price)));
    }
}

// The signal price is frozen at acceptance, so it composes with SizeTime.
// With AtMatch the basis still converts at that frozen price even though the
// candidate is a different bar at a different price.
void the_frozen_signal_price_survives_to_a_later_candidate() {
    auto setup = gridded("l3b-price-frozen");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    TermsHost host;
    std::vector<double> opened;
    host.notification = [&](Host&, const no::ExecutionAppliedEvent& event) {
        CHECK(event.resolved_price == 200.0);
        opened.push_back(event.opened_units);
    };
    bool submitted = false;
    host.calculation = [&](Host& base) {
        auto& h = static_cast<TermsHost&>(base);
        if (submitted) return;
        submitted = true;
        // Frozen signal price, resolved at the candidate.
        put(h, sized_open(no::CashValue{5000.0}, no::Side::Long, no::SizeTime::AtMatch,
                          no::SizePrice::Signal, "at-match-signal"));
        // The kernel's own candidate price, for contrast.
        put(h, sized_open(no::CashValue{5000.0}, no::Side::Long, no::SizeTime::AtMatch,
                          no::SizePrice::Resolved, "at-match-resolved"));
    };
    run(host, setup, {100.0, 200.0, 200.0});
    completed(host);
    scenario = "at-match keeps the frozen signal price";
    REQUIRE(opened.size() == 2);
    CHECK(bits(opened[0]) == bits(50.0));
    CHECK(bits(opened[1]) == bits(25.0));
}

void market_cash_at_acceptance() {
    auto setup = gridded("market-cash", 1, 10);
    setup.quantity_grid = 1;
    for (auto side : {no::Side::Long, no::Side::Short}) {
        TermsHost host;
        const auto fill = open_once(host, setup,
            sized_open(no::CashValue{1000}, side, no::SizeTime::AtAcceptance,
                       no::SizePrice::Resolved, "market"), {100});
        // expectation corrected: 9 -> 10 and -11 -> -10, because Resolved divides by the price of the
        // moment, not moved by slippage: 1000 / 100 (docs/pages/native-engine.md, "The sizing price",
        // and 1.16.0).
        CHECK(fill.opened_units == (side == no::Side::Long ? 10 : -10));
    }
}

// "Both mark the current book at the sizing price" (docs/pages/native-engine.md, "Sizing without a host
// override"). 50 units bought at 102, or sold at 98, leave 10000 at that price and 9900 at the plain 100.
void a_share_fixed_at_the_call_marks_the_book_at_its_price() {
    auto setup = gridded("share-at-the-call", 1, 2);
    setup.initial_capital = 10000;
    for (const auto side : {no::Side::Long, no::Side::Short}) {
        const bool buy = side == no::Side::Long;
        for (const auto price : {no::SizePrice::Signal, no::SizePrice::Resolved}) {
            Host host;
            host.calculation = [&](Host& h) {
                if (h.calculations == 1) put(h, tx(buy ? 50 : -50));
                if (h.calculations == 2)
                    put(h, sized_open(no::EquityFraction{0.1}, side, no::SizeTime::AtAcceptance, price, "share"));
            };
            run(host, setup, {100, 100, 100});
            completed(host);
            const auto fills = events<no::ExecutionAppliedEvent>(host);
            REQUIRE(fills.size() == 2);
            const double quotient = price == no::SizePrice::Resolved ? 990.0 / 100 : 1000.0 / (buy ? 102 : 98);
            CHECK(std::abs(fills[1].opened_units) == whole_units(quotient));
        }
    }
}

// The prices an order waits for, and the one it trades at, play no part in a size fixed at the call:
// 1100 / 100, and 990 / 100 cut to whole units (docs/pages/native-engine.md, "The sizing price").
// expectation corrected: 10 -> 11 and -10 -> -9 for the stop-limits, for that reason, and as in 1.16.0.
void a_waiting_order_is_sized_by_the_price_of_the_call() {
    auto setup = gridded("size-at-the-call", 1, 2);
    setup.quantity_grid = 1;
    struct Row { const char* name; no::Side side; no::Trigger trigger; double arms, trades; };
    for (const Row& row : {Row{"buy stop-limit", no::Side::Long, no::StopLimit{110, 115}, 110, 110},
                           Row{"buy stop", no::Side::Long, no::Stop{110}, 110, 110},
                           Row{"buy limit", no::Side::Long, no::Limit{80}, 80, 80},
                           Row{"sell stop-limit", no::Side::Short, no::StopLimit{90, 95}, 90, 95},
                           Row{"sell stop", no::Side::Short, no::Stop{90}, 90, 90},
                           Row{"sell limit", no::Side::Short, no::Limit{120}, 120, 120}}) {
        scenario = row.name;
        const bool buy = row.side == no::Side::Long;
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            auto order = sized_open(no::CashValue{buy ? 1100.0 : 990.0}, row.side, no::SizeTime::AtAcceptance,
                                    no::SizePrice::Resolved, "entry");
            order.trigger = row.trigger;
            put(h, order);
        };
        run(host, setup, {100, row.arms, row.trades});
        completed(host);
        CHECK(host.physical_position().signed_units == (buy ? 11 : -9));
    }
}

// 4.35 buys 435 whole units at 0.01, though 4.35 / 0.01 is 434.99999999999994 in binary. The order uses up
// the money exactly, and the account has it.
void an_order_for_all_the_money_gets_its_units() {
    auto setup = spec("all-the-money");
    setup.initial_capital = 4.35;
    setup.initial_margin_fraction = 1;
    setup.quantity_grid = 1;
    for (auto time : {no::SizeTime::AtMatch, no::SizeTime::AtAcceptance}) {
        for (auto side : {no::Side::Long, no::Side::Short}) {
            Host host;
            host.calculation = [&](Host& h) {
                if (h.calculations == 1)
                    put(h, sized_open(no::EquityFraction{1}, side, time, no::SizePrice::Resolved, "all"));
            };
            run(host, setup, {0.01, 0.01});
            completed(host);
            CHECK(host.physical_position().signed_units == (side == no::Side::Long ? 435 : -435));
        }
    }
}

// Half a unit at the call is no refusal: the host can still give units at the fill.
void a_host_gives_units_where_the_money_buys_none() {
    auto setup = spec("less-than-a-step");
    setup.quantity_grid = 1;
    for (auto side : {no::Side::Long, no::Side::Short}) {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            CHECK(!std::holds_alternative<no::RemainingUnits>(facts.remaining));
            return no::ExecutionTerms{facts.default_resolved_price, 1.0, no::OpeningShape::Transact};
        };
        host.calculation = [&](Host& h) {
            if (h.calculations == 1)
                put(h, sized_open(no::CashValue{50}, side, no::SizeTime::AtAcceptance,
                                  no::SizePrice::Resolved, "half"));
        };
        run(host, setup, {100, 100});
        completed(host);
        CHECK(host.physical_position().signed_units == (side == no::Side::Long ? 1 : -1));
    }
}

// ===========================================================================
// 2. Placement-time units: visible to the host in one pass, and an admission
//    input before the request exists.
// ===========================================================================

void the_acceptance_quantity_reaches_the_host_in_one_pass() {
    auto setup = gridded("l3b-one-pass");
    TermsHost host;
    std::optional<double> published;
    int passes = 0;
    host.resolver = [&](const NativeExecutionTermsFacts& facts) {
        ++passes;
        if (const auto* units = std::get_if<no::RemainingUnits>(&facts.remaining)) {
            published = units->q;
        }
        return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                   no::OpeningShape::Transact};
    };
    const auto applied = open_once(
        host, setup,
        sized_open(no::CashValue{5000.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                   no::SizePrice::Signal, "frozen"),
        {2500.70});
    scenario = "the frozen quantity is published to the host";
    // Exactly one terms pass, and it already carried the kernel's number.
    CHECK(passes == 1);
    REQUIRE(published.has_value());
    // expectation corrected: the uncut quotient -> 1.99944015, because 199944015 whole units
    // of 1e-8 are frozen at acceptance.
    const double frozen = whole_units(5000.0 / nearest_tick(2500.70, 0.01));
    CHECK(bits(*published) == bits(frozen));
    CHECK(bits(applied.opened_units) == bits(*published));
    // The precommit view saw the same quantity, on the same single pass.
    REQUIRE(host.precommit_views.size() == 1);
    CHECK(bits(host.precommit_views.front().inspected_opened_units) == bits(*published));

    // A host that answers with its own units overrides the kernel's, and the
    // number it overrode was in front of it when it decided.
    TermsHost override_host;
    std::optional<double> seen;
    override_host.resolver = [&](const NativeExecutionTermsFacts& facts) {
        if (const auto* units = std::get_if<no::RemainingUnits>(&facts.remaining)) {
            seen = units->q;
        }
        // The host's own quirk floor: whole units only.
        const double floored = seen ? std::floor(*seen) : 0.0;
        return no::ExecutionTerms{facts.default_resolved_price, floored,
                                   no::OpeningShape::Transact};
    };
    const auto overridden = open_once(
        override_host, setup,
        sized_open(no::CashValue{5000.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                   no::SizePrice::Signal, "frozen"),
        {2500.70});
    scenario = "a host override still has the last word";
    REQUIRE(seen.has_value());
    // The host sees the accepted whole-step quantity.
    CHECK(bits(*seen) == bits(frozen));
    // expectation corrected: accepted quantity -> its floor, because the units a host returns at the
    // fill replace the kernel's (docs/pages/native-engine.md, "Sizing without a host override", and 1.16.0).
    CHECK(bits(overridden.opened_units) == bits(std::floor(*seen)));
    CHECK(bits(overridden.opened_units) != bits(*seen));
}

// Both stops can rest, but only one can open.
void lot_and_unit_caps_check_the_resulting_book() {
    for (bool lots : {true, false}) {
    auto setup = spec("placed-orders");
    if (lots) setup.max_open_lots = 1;
    else setup.max_abs_units = 1;
    setup.quantity_grid = 1;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        for (int i : {1, 2}) {
            auto request = sized_open(no::CashValue{102}, no::Side::Long, no::SizeTime::AtAcceptance,
                                      no::SizePrice::Signal, i == 1 ? "earlier" : "later");
            request.trigger = no::Stop{100.0 + i};
            put(h, request);
        }
    };
    run(host, setup, {100, 103});
    completed(host);
    CHECK(host.lots().size() == 1);
    CHECK(host.physical_position().signed_units == 1);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().opened_units == 1 && fills.front().resolved_price == 103);
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(refused.size() == 1);
    CHECK(refused[0].reason == (lots ? no::MatchRejectReason::MaxOpenLots
                                     : no::MatchRejectReason::MaxAbsUnits));
    }
}

void order_price_and_equity_mark() {
    auto s = spec("limit-money");
    s.price_tick = 1;
    s.slippage_ticks = 1;
    s.quantity_grid = 1;
    Host limit;
    limit.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto r = sized_open(no::CashValue{9800}, no::Side::Long, no::SizeTime::AtAcceptance,
                            no::SizePrice::Signal, "limit");
        r.trigger = no::Limit{98};
        put(h, r);
    };
    run(limit, s, {100.4, 98});
    completed(limit);
    // expectation corrected: 100 -> 96, because Signal divides by the price of the moment plus the
    // slippage, whatever the order waits for: 9800 / (100.4 + 1) = 96.6 (docs/pages/native-engine.md,
    // "The sizing price", and 1.16.0).
    CHECK(limit.physical_position().signed_units == 96);
    // expectation corrected: 920 -> 560, because a sale that only makes the
    // position smaller is not asked for money (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0): after the loss of 200 the nine units
    // left would need 9 * 80 at the higher rate, and the account has 360.
    s.initial_capital = 560;
    Host expensive;
    auto& margin = s.margin.emplace();
    margin.initial_long = .5;
    margin.initial_short = 1;
    expensive.calculation = [](Host& h) {
        if (h.calculations == 1) apply(h, put(h, tx(10)));
        else put(h, sized_open(no::CashValue{79}, no::Side::Short, no::SizeTime::AtAcceptance,
                               no::SizePrice::Signal, "cut"));
    };
    run(expensive, s, {99, 80});
    completed(expensive);
    CHECK(expensive.physical_position().signed_units == 9);
}

void a_working_stop_pays_for_both_units_at_its_fill() {
    auto s = spec("opening-budget");
    s.initial_margin_fraction = 1;
    s.quantity_grid = 1;
    s.initial_capital = 110;
    Host gap;
    gap.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        put(h, tx(1));
        put(h, {no::Transact{1}, "second", "", no::Stop{104}});
    };
    run(gap, s, {100, 105});
    completed(gap);
    // expectation corrected: 2 units -> 1 and a refusal, because the stop is
    // asked at its fill for the position it leaves (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0): 2 * 105 = 210 does not fit 110 + 5.
    const auto fills = events<no::ExecutionAppliedEvent>(gap);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().resolved_price == 100);
    CHECK(gap.physical_position().signed_units == 1);
    const auto refused = events<no::MatchRejectedEvent>(gap);
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().request().label == "second");
    CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
}

void each_slice_uses_the_supplied_price() {
    auto s = spec("opening-slices");
    s.initial_capital = 200;
    s.initial_margin_fraction = 1;
    s.quantity_grid = 1;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations <= 2) put(h, tx(1));
    };
    run(host, s, {100, 80, 105});
    completed(host);
    // The first unit has gained 25 at the open of 105: 2 * 105 = 210 fits 225.
    CHECK(host.physical_position().signed_units == 2);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].resolved_price == 80 && fills[1].resolved_price == 105);
    CHECK(fills[1].cursor.point.interval_index == 2);
}

void a_cut_spends_only_its_cancel_group() {
    auto s = spec("cut-gap");
    s.initial_capital = 500;
    s.initial_margin_fraction = .5;
    s.quantity_grid = 1;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) apply(h, put(h, tx(10)));
        if (h.calculations != 2) return;
        auto cut = tx(-5, "cut");
        cut.trigger = no::Limit{120};
        cut.group = no::Member{1, 1, no::GroupEffect::Cancel};
        put(h, cut);
        cut.label = "sibling";
        cut.trigger = no::Stop{75};
        cut.group = no::Member{1, 2, no::GroupEffect::Cancel};
        put(h, cut);
        // "What happens to the others of a group is what the order that traded names, whatever they
        // name" (include/pineforge/native_order.hpp, GroupEffect).
        cut.label = "lowering sibling";
        cut.group = no::Member{1, 3, no::GroupEffect::Reduce};
        put(h, cut);
        // Another number is another group.
        cut.label = "separate";
        cut.group = no::Member{2, 3, no::GroupEffect::Reduce};
        put(h, cut);
    };
    // expectation corrected: 120 -> 130, because no price is too high for
    // a sale that only makes the position smaller: it is not asked for
    // money (docs/pages/native-engine.md, "Opening admission", and 1.16.0).
    run(host, s, {100, 80, 130, 75});
    completed(host);
    CHECK(host.physical_position().signed_units == 0);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 3);
    CHECK(fills[1].request().label == "cut" && fills[1].resolved_price == 130);
    CHECK(fills.back().request().label == "separate" && fills.back().resolved_price == 75);
    CHECK(events<no::MatchRejectedEvent>(host).empty());
    const auto removed = events<no::CancelledEvent>(host);
    // expectation corrected: 1 -> 2 group cancellations, because the cut also ends the sibling that
    // names Reduce itself. The order of the other group is the one that trades at 75.
    REQUIRE(removed.size() == 2);
    CHECK(removed[0].request().label == "sibling");
    CHECK(removed[1].request().label == "lowering sibling");
    for (const auto& end : removed) {
        CHECK(end.reason == no::CancelReason::Group);
        CHECK(end.cause && end.cause->ordinal == fills[1].ordinal);
    }
}

// The price a stop waits for decides when it trades, not how much.
void a_stop_takes_its_size_from_the_call() {
    auto s = gridded("working-stop", 1);
    s.quantity_grid = 1;
    Host buy;
    buy.set_syminfo_metadata("pricescale", 1);
    buy.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto r = sized_open(no::CashValue{1060}, no::Side::Long, no::SizeTime::AtAcceptance,
                            no::SizePrice::Signal, "buy");
        r.trigger = no::Stop{105.2};
        put(h, r);
    };
    run(buy, s, {100, 105.3, 106});
    completed(buy);
    const auto fills = events<no::ExecutionAppliedEvent>(buy);
    REQUIRE(fills.size() == 1);
    // expectation corrected: 106 at the third bar -> 105 at the second, because `QuantizeFills`
    // "compares raw prices like `None` and puts each fill on the tick" (docs/pages/native-engine.md,
    // "Price grid"), as in 1.16.0: 105.3 reaches the 105.2, and its nearest tick is 105.
    CHECK(fills[0].interval_index() == 1 && fills[0].resolved_price == 105);
    // 1060 / 100, cut to whole units.
    CHECK(fills[0].opened_units == 10);

    Host sell;
    sell.set_syminfo_metadata("pricescale", 1);
    s.slippage_ticks = 1;
    sell.calculation = [](Host& h) {
        auto r = sized_open(no::CashValue{100}, no::Side::Short, no::SizeTime::AtAcceptance,
                            no::SizePrice::Signal, "sell");
        r.trigger = no::Stop{.4};
        put(h, r);
        CHECK(h.native_working_requests().size() == 1);
    };
    run(sell, s, {3});
    // expectation corrected: RE10024 at the call -> an order that waits, because the stop at 0.4 plays no
    // part in its size: 100 / (3 - 1) (docs/pages/native-engine.md, "The sizing price", and 1.16.0).
    completed(sell);
    CHECK(sell.physical_position().signed_units == 0);
}

void a_negative_signal_price_is_checked_at_conversion() {
    auto setup = gridded("negative-sizing-price", 1, 3);
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    for (auto time : {no::SizeTime::AtMatch, no::SizeTime::AtAcceptance}) {
        Host host;
        bool accepted = false;
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            const auto result = h.submit(sized_open(no::CashValue{100}, no::Side::Short, time,
                                                    no::SizePrice::Signal, "sell"));
            accepted = result.status == no::SubmitStatus::Accepted && result.handle;
        };
        // The sale sizes at 2 - 3 = -1. The next open would offer 12 - 3 = 9.
        run(host, setup, {2, 12});
        // expectation corrected: RE10024 at the call -> taken, and TermsUnresolved at the next open, for a
        // size fixed at the call too, because money that buys no units is no refusal of the call
        // (docs/pages/native-engine.md, "Sizing without a host override", and 1.16.0).
        CHECK(accepted);
        completed(host);
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(refused.size() == 1);
        CHECK(refused.front().request().label == "sell");
        CHECK(refused.front().reason == no::MatchRejectReason::TermsUnresolved);
        CHECK(events<no::ExecutionAppliedEvent>(host).empty());
        CHECK(host.native_working_requests().empty());
        CHECK(host.lots().empty());
        CHECK(host.physical_position().signed_units == 0);
    }
}

// Below zero money buys nothing: the order is taken and ends at its fill, and the run goes on
// (docs/pages/native-engine.md, "Sizing without a host override").
void money_buys_nothing_below_zero() {
    auto setup = spec("money-below-zero");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;  // takes bars below zero
    for (auto side : {no::Side::Long, no::Side::Short}) {
        Host host;
        host.calculation = [side](Host& h) {
            const auto send = [&](const char* label, no::SizeTime time, no::SizePrice price) {
                put(h, sized_open(no::CashValue{100}, side, time, price, label));
            };
            if (h.calculations == 1) {
                send("at the match, 2", no::SizeTime::AtMatch, no::SizePrice::Resolved);
                send("at the match, by the call's price", no::SizeTime::AtMatch, no::SizePrice::Signal);
                send("at the call, -2", no::SizeTime::AtAcceptance, no::SizePrice::Resolved);
            }
            if (h.calculations == 2) send("at the match, -2", no::SizeTime::AtMatch, no::SizePrice::Resolved);
        };
        run(host, setup, {-2, 2, -2, -2});
        completed(host);
        CHECK(host.calculations == 4);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        CHECK(fills[0].request().label == "at the match, 2" && fills[0].resolved_price == 2);
        CHECK(fills[0].opened_units == (side == no::Side::Long ? 50 : -50));  // 100 / 2
        const auto ends = events<no::MatchRejectedEvent>(host);
        const char* const without_units[] = {
            "at the match, by the call's price", "at the call, -2", "at the match, -2"};
        REQUIRE(ends.size() == 3);
        for (std::size_t i = 0; i < ends.size(); ++i) {
            CHECK(ends[i].request().label == without_units[i]);
            CHECK(ends[i].reason == no::MatchRejectReason::TermsUnresolved);
        }
        CHECK(host.native_working_requests().empty());
    }
}

void frozen_cuts_are_not_asked_for_money() {
    auto setup = spec("cut-at-call");
    // expectation corrected: 560 -> 500, because a sale that only makes the
    // position smaller is not asked for money (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0): after the loss of 200 the account has
    // 300, and the nine units left would need 9 * 80 / 2 = 360.
    setup.initial_capital = 500;
    setup.initial_margin_fraction = .5;
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) {
            apply(h, put(h, tx(10)));
            return;
        }
        // Neither frozen sale opens a position.
        const auto cut = [&](double cash) {
            return h.submit(sized_open(no::CashValue{cash}, no::Side::Short, no::SizeTime::AtAcceptance,
                                       no::SizePrice::Resolved, "reduce"));
        };
        CHECK(cut(80).status == no::SubmitStatus::Accepted);
        CHECK(cut(240).status == no::SubmitStatus::Accepted);
    };
    run(host, setup, {100, 80});
    completed(host);
    CHECK(host.physical_position().signed_units == 6);
}

void the_acceptance_quantity_is_an_admission_input_at_placement() {
    // max_abs_units: 100 % of 10 000 at a price of 100 is 100 units, over a
    // 30-unit cap. The command never becomes a request.
    {
        auto setup = spec("l3b-admit-units");
        setup.max_abs_units = 30.0;
        TermsHost host;
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            const auto result = h.submit(sized_open(
                no::EquityFraction{1.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                no::SizePrice::Signal, "over-cap"));
            CHECK(result.status == no::SubmitStatus::Rejected);
            REQUIRE(result.reason.has_value());
            CHECK(*result.reason == no::RequestRejectReason::PlacementAdmission);
            CHECK(!result.handle.has_value());
            CHECK(h.native_working_requests().empty());
            expect_placement_refusal(h, sized_open(
                no::EquityFraction{1.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                no::SizePrice::Resolved, "over-cap"));
            CHECK(h.native_working_requests().empty());
            CHECK(h.lots().empty());
            // The same basis inside the cap is accepted and books.
            const auto ok = apply(h, put(h, sized_open(
                no::EquityFraction{0.2}, no::Side::Long, no::SizeTime::AtAcceptance,
                no::SizePrice::Signal, "in-cap")));
            CHECK(bits(ok.opened_units) == bits(20.0));
            // The units already held count, and a turn counts what it leaves.
            const auto budget = [](double cash, no::Side side) {
                return sized_open(no::CashValue{cash}, side, no::SizeTime::AtAcceptance,
                                  no::SizePrice::Signal, "budget");
            };
            expect_placement_refusal(h, budget(1100, no::Side::Long));
            CHECK(apply(h, put(h, budget(1000, no::Side::Long))).opened_units == 10);
            CHECK(h.physical_position().signed_units == 30);
            expect_placement_refusal(h, budget(6100, no::Side::Short));
            CHECK(h.physical_position().signed_units == 30);
            apply(h, put(h, budget(6000, no::Side::Short)));
            CHECK(h.physical_position().signed_units == -30);
        };
        scenario = "max_abs_units rejects at placement";
        run(host, setup, {100.0});
        completed(host);
        CHECK(reached);
    }

    // max_open_lots counts the lot the frozen quantity would add.
    {
        auto setup = spec("l3b-admit-lots");
        setup.max_open_lots = 1;
        TermsHost host;
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            (void)apply(h, put(h, tx(1.0, "first-lot")));
            const auto result = h.submit(sized_open(
                no::EquityFraction{0.2}, no::Side::Long, no::SizeTime::AtAcceptance,
                no::SizePrice::Signal, "second-lot"));
            CHECK(result.status == no::SubmitStatus::Rejected);
            REQUIRE(result.reason.has_value());
            CHECK(*result.reason == no::RequestRejectReason::PlacementAdmission);
        };
        scenario = "max_open_lots rejects at placement";
        run(host, setup, {100.0});
        completed(host);
        CHECK(reached);
    }

    // The initial-margin gate, at the sizing price: 20 000 of notional on
    // 10 000 of equity at a full initial fraction.
    {
        auto setup = spec("l3b-admit-margin");
        setup.initial_margin_fraction = 1.0;
        TermsHost host;
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            const auto result = h.submit(sized_open(
                no::CashValue{20000.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                no::SizePrice::Signal, "over-margin"));
            CHECK(result.status == no::SubmitStatus::Rejected);
            REQUIRE(result.reason.has_value());
            CHECK(*result.reason == no::RequestRejectReason::PlacementAdmission);
            // Half the notional fits.
            const auto ok = h.submit(sized_open(
                no::CashValue{5000.0}, no::Side::Long, no::SizeTime::AtAcceptance,
                no::SizePrice::Signal, "in-margin"));
            CHECK(ok.status == no::SubmitStatus::Accepted);
        };
        scenario = "initial margin rejects at placement";
        run(host, setup, {100.0});
        completed(host);
        CHECK(reached);
    }

    // AtMatch has no placement quantity, so it is admitted at submit and the
    // candidate keeps the one gate it always had.
    {
        auto setup = spec("l3b-admit-at-match");
        setup.max_abs_units = 30.0;
        TermsHost host;
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            const auto target = expect_acceptance(h, sized_open(
                no::EquityFraction{1.0}, no::Side::Long, no::SizeTime::AtMatch,
                no::SizePrice::Resolved, "over-cap-at-match"));
            const auto outcome = h.execute_current(command(target));
            const auto* rejected = std::get_if<no::MatchRejectedEvent>(&outcome);
            REQUIRE(rejected);
            CHECK(rejected->reason == no::MatchRejectReason::MaxAbsUnits);
            CHECK(h.native_working_requests().empty());
            CHECK(h.lots().empty());
        };
        scenario = "at-match is still admitted at the candidate";
        run(host, setup, {100.0});
        completed(host);
        CHECK(reached);
    }
}

// ===========================================================================
// 3. A kernel-sized opening may name the reversal shapes.
// ===========================================================================

void a_match_target_spends_the_funds_of_its_fill() {
    auto setup = spec("deferred-target-funds");
    setup.initial_capital = 150;
    setup.initial_margin_fraction = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    for (double price : {50.0, 51.0, 75.0, 76.0}) {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            if (std::holds_alternative<no::Sized>(facts.definition->request.intent))
                return no::ExecutionTerms{facts.default_resolved_price, 2.0, no::OpeningShape::ReverseTo};
            return no::ExecutionTerms{facts.default_resolved_price, std::nullopt};
        };
        host.calculation = [](Host& h) {
            if (h.calculations != 1) return;
            apply(h, put(h, tx(1)));
            put(h, sized_open(no::CashValue{100}, no::Side::Short, no::SizeTime::AtMatch,
                              no::SizePrice::Resolved, "turn"));
        };
        run(host, setup, {100, price});
        completed(host);
        // expectation corrected: -2 -> 1 at 75, because two units are asked at
        // the fill with what the unit held has lost by then
        // (docs/pages/native-engine.md, "Opening admission", and 1.16.0):
        // 2 * 75 = 150 does not fit 150 - 25. At 50 they need 100 and have 100.
        CHECK(host.physical_position().signed_units == (price == 50 ? -2 : 1));
        CHECK(events<no::MatchRejectedEvent>(host).size() == (price == 50 ? 0u : 1u));
    }
}

void a_kernel_sized_opening_serves_the_reversal_shapes() {
    // ReverseTo uses the sized quantity as the target at either sizing time.
    for (const auto time : {no::SizeTime::AtAcceptance, no::SizeTime::AtMatch}) {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            if (facts.definition->request.label != "reverse") {
                return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                           no::OpeningShape::Transact};
            }
            return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                       no::OpeningShape::ReverseTo};
        };
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            (void)apply(h, put(h, tx(10.0, "long")));
            REQUIRE(h.lots().size() == 1);
            const auto sell = put(h, sized_open(no::CashValue{2000.0}, no::Side::Short, time,
                                                 no::SizePrice::Signal, "reverse"));
            const auto preview = h.inspect_current_execution(command(sell));
            CHECK(!preview.terms_rejection && preview.account.signed_units_after == -20.0);
            const auto applied = apply(h, sell);
            CHECK(bits(applied.closed_units) == bits(10.0));
            CHECK(bits(applied.opened_units) == bits(-20.0));
            REQUIRE(h.lots().size() == 1);
            CHECK(bits(h.lots().front().qty) == bits(20.0));
            CHECK(h.rows().size() == 1);
        };
        scenario = "kernel-sized ReverseTo";
        run(host, gridded("l3b-shape-reverse"), {100.0});
        completed(host);
        CHECK(reached);
    }

    // CloseOpposite: the sized units close the opposite book and open nothing.
    {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            if (facts.definition->request.label != "close-opposite") {
                return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                           no::OpeningShape::Transact};
            }
            return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                       no::OpeningShape::CloseOpposite};
        };
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            (void)apply(h, put(h, tx(10.0, "long")));
            const auto applied = apply(h, put(h, sized_open(
                no::CashValue{400.0}, no::Side::Short, no::SizeTime::AtAcceptance,
                no::SizePrice::Signal, "close-opposite")));
            // 400 of cash at 100 is 4 units of the 10-unit long, closed only.
            CHECK(bits(applied.closed_units) == bits(4.0));
            CHECK(bits(applied.opened_units) == bits(0.0));
            REQUIRE(h.lots().size() == 1);
            CHECK(bits(h.lots().front().qty) == bits(6.0));
        };
        scenario = "kernel-sized CloseOpposite";
        run(host, gridded("l3b-shape-close-opposite"), {100.0});
        completed(host);
        CHECK(reached);
    }

    // CloseOpposite that consumes the whole opposite book flattens it.
    {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            if (facts.definition->request.label != "flatten-opposite") {
                return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                           no::OpeningShape::Transact};
            }
            return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                       no::OpeningShape::CloseOpposite};
        };
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            (void)apply(h, put(h, tx(10.0, "long")));
            const auto applied = apply(h, put(h, sized_open(
                no::CashValue{1000.0}, no::Side::Short, no::SizeTime::AtAcceptance,
                no::SizePrice::Signal, "flatten-opposite")));
            CHECK(bits(applied.closed_units) == bits(10.0));
            CHECK(h.lots().empty());
        };
        scenario = "kernel-sized CloseOpposite flattens";
        run(host, gridded("l3b-shape-flatten"), {100.0});
        completed(host);
        CHECK(reached);
    }

    // A shape supplied at the match needs an opposite book, and a
    // reduce-shaped claim may not exceed it.
    {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            const auto& label = facts.definition->request.label;
            if (label == "no-opposite") {
                return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                           no::OpeningShape::ReverseTo};
            }
            if (label == "over-opposite") {
                return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                           no::OpeningShape::CloseOpposite};
            }
            return no::ExecutionTerms{facts.default_resolved_price, std::nullopt,
                                       no::OpeningShape::Transact};
        };
        bool reached = false;
        host.calculation = [&](Host& base) {
            auto& h = static_cast<TermsHost&>(base);
            if (reached) return;
            reached = true;
            const auto flat = put(h, sized_open(
                no::CashValue{1000.0}, no::Side::Short, no::SizeTime::AtMatch,
                no::SizePrice::Signal, "no-opposite"));
            const auto outcome = h.execute_current(command(flat));
            const auto* rejected = std::get_if<no::MatchRejectedEvent>(&outcome);
            REQUIRE(rejected);
            CHECK(rejected->reason == no::MatchRejectReason::NoOppositeExposure);

            (void)apply(h, put(h, tx(5.0, "long")));
            const auto over = put(h, sized_open(
                no::CashValue{1000.0}, no::Side::Short, no::SizeTime::AtMatch,
                no::SizePrice::Signal, "over-opposite"));
            const auto second = h.execute_current(command(over));
            const auto* refused = std::get_if<no::MatchRejectedEvent>(&second);
            REQUIRE(refused);
            CHECK(refused->reason == no::MatchRejectReason::InvalidTerms);
            CHECK(bits(h.lots().front().qty) == bits(5.0));
        };
        scenario = "kernel-sized shapes still need an opposite book";
        run(host, gridded("l3b-shape-guards"), {100.0});
        completed(host);
        CHECK(reached);
    }
}

// ===========================================================================
// 4. The adapter is untouched by all of it.
// ===========================================================================

void the_defaults_leave_every_established_resolution_alone() {
    // expectation corrected: AtAcceptance -> AtMatch and true -> false, because
    // a program written for 1.16.0 that names neither keeps what it got there.
    no::Sized defaulted;
    CHECK(defaulted.price == no::SizePrice::Resolved);
    CHECK(defaulted.time == no::SizeTime::AtMatch);
    CHECK(!defaulted.reserve_percent_fee);
    no::ScopeFraction fraction;
    CHECK(fraction.basis == no::ScopeBasis::AtMatch);
    CHECK(fraction.claim == no::ScopeClaim::Gross);

    TermsHost a;
    const auto first = open_once(
        a, spec("l3b-default"),
        sized_open(no::CashValue{1000.0}, no::Side::Long, no::SizeTime::AtMatch,
                   no::SizePrice::Resolved, "defaulted", /*reserve_fee=*/false),
        {100.0});
    TermsHost b;
    no::Request implicit;
    implicit.intent = no::Sized{no::Side::Long, no::CashValue{1000.0}};
    implicit.label = "defaulted";
    const auto second = open_once(b, spec("l3b-default"), implicit, {100.0});
    scenario = "an explicit default is the implicit default";
    CHECK(bits(first.opened_units) == bits(second.opened_units));
    CHECK(a.native_continuation_hash() == b.native_continuation_hash());
}

}  // namespace

int main() {
    test("order price and equity mark", order_price_and_equity_mark);
    test("a working stop pays for both units at its fill", a_working_stop_pays_for_both_units_at_its_fill);
    test("partial fills use the supplied price", each_slice_uses_the_supplied_price);
    test("a cut spends only its cancel group", a_cut_spends_only_its_cancel_group);
    test("a stop takes its size from the call", a_stop_takes_its_size_from_the_call);
    test("a negative signal price is checked at conversion", a_negative_signal_price_is_checked_at_conversion);
    test("money buys nothing below zero", money_buys_nothing_below_zero);
    test("lot and unit caps check the resulting book", lot_and_unit_caps_check_the_resulting_book);
    test("frozen cuts are not asked for money", frozen_cuts_are_not_asked_for_money);
    test("the signal rule sizes against the expected fill price",
         the_signal_rule_sizes_against_the_expected_fill_price);
    test("the signal price carries the run slippage",
         the_signal_price_carries_the_run_slippage_on_the_requests_side);
    test("the frozen signal price survives to a later candidate",
         the_frozen_signal_price_survives_to_a_later_candidate);
    test("market cash at acceptance", market_cash_at_acceptance);
    test("a share fixed at the call marks the book at its price", a_share_fixed_at_the_call_marks_the_book_at_its_price);
    test("a waiting order is sized by the price of the call", a_waiting_order_is_sized_by_the_price_of_the_call);
    test("an order for all the money gets its units", an_order_for_all_the_money_gets_its_units);
    test("a host gives units where the money buys none", a_host_gives_units_where_the_money_buys_none);
    test("the acceptance quantity reaches the host in one pass",
         the_acceptance_quantity_reaches_the_host_in_one_pass);
    test("the acceptance quantity is an admission input at placement",
         the_acceptance_quantity_is_an_admission_input_at_placement);
    test("a target chosen at the match spends the funds of its fill", a_match_target_spends_the_funds_of_its_fill);
    test("a kernel-sized opening serves the reversal shapes",
         a_kernel_sized_opening_serves_the_reversal_shapes);
    test("the defaults leave every established resolution alone",
         the_defaults_leave_every_established_resolution_alone);
    std::printf("R5 L3b sizing price rule: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
