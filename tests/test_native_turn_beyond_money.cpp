// SPDX-License-Identifier: Apache-2.0
// A native order is never cut. The money is asked at the fill of an opening:
// the whole position the fill leaves, at the price of the fill, has to fit the
// equity there. What does not fit is refused whole, and nothing else changes.
//
// docs/pages/native-engine.md, "Opening admission": "The fill is refused with
// `MatchRejectReason::InitialMargin` when `resulting_abs_notional ×
// initial_<side> > marked_equity − ticket`." Version 1.16.0 has the same rule,
// and the ladders, the two entries, the loss and the two turns by a stop end
// the same way when they run there.
//
// Every account has 10,000 and pays no fee. A target of 101 needs
// 101 * 100 = 10,100 at an initial margin of 1. A target of 250 needs
// 250 * 100 * 0.5 = 12,500 at a half.
//
// Red before: the money was asked when an order was sent, for that order alone
// and with what the account had there, and a limit was not asked again. All
// steps of a ladder traded, and an entry was refused although a sale freed its
// money first.
#include "native_terms_fixture.hpp"

#include <cstdio>
#include <string>

using namespace r4_test;
using namespace r4_terms;

namespace {

NativeRunSpec funded(double fraction) {
    auto setup = spec("turn-beyond-money");
    setup.initial_margin_fraction = fraction;
    return setup;
}

no::Request order(no::OrderIntent intent, const char* label, const no::Trigger& trigger = no::Market{}) {
    return {std::move(intent), label, "", trigger};
}

no::Request turn(double units, const no::Trigger& trigger = no::Market{}) {
    return order(no::ReverseTo{units}, "turn", trigger);
}

// The units are worked out and frozen when the order is sent.
no::Sized frozen(double side, double cash) {
    no::Sized size;
    size.side = side > 0 ? no::Side::Long : no::Side::Short;
    size.basis = no::CashValue{cash};
    size.time = no::SizeTime::AtAcceptance;
    return size;
}

void the_link_carries_the_whole_target() {
    const auto setup = funded(1);
    const no::WorkingRequestCore journal(setup.identity);
    NativeOrderLink link(journal, setup, order_machine::fill_run_grid(setup.price_tick, 1));
    PyramidEntry lot{};
    lot.entry_incarnation = 1;
    lot.qty = 2;
    lot.price = 100;
    planted::tell(link, {lot}, PositionSide::LONG);
    link.start(100);
    // expectation corrected: refused for the money, no units -> the whole
    // target, because the money is asked at the fill and not at the call.
    const auto beyond = link.quote(turn(-150), -150);
    CHECK(beyond.why == order_machine::Outcome::Why::None);
    // Two units close and a hundred and fifty open.
    CHECK(link.units(beyond.steps) == 152);
    const auto carried = link.quote(turn(-100), -100);
    CHECK(carried.why == order_machine::Outcome::Why::None);
    CHECK(link.units(carried.steps) == 102);
}

struct Fill {
    std::string label;
    double price;
};

struct End {
    std::vector<Fill> fills;
    std::vector<std::string> refused;  // at the fill, for the money
    double held;
};

void play(const char* label, const NativeRunSpec& setup, std::initializer_list<double> prices,
          const std::function<void(Host&)>& orders, const End& end) {
    test(label, [&] {
        Host host;
        host.calculation = orders;
        run(host, setup, prices);
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(fills.size() == end.fills.size() && refused.size() == end.refused.size());
        for (std::size_t i = 0; i < fills.size(); ++i) {
            CHECK(fills[i].request().label == end.fills[i].label);
            CHECK(fills[i].resolved_price == end.fills[i].price);
        }
        for (std::size_t i = 0; i < refused.size(); ++i) {
            CHECK(refused[i].request().label == end.refused[i]);
            CHECK(refused[i].reason == no::MatchRejectReason::InitialMargin);
        }
        CHECK(host.physical_position().signed_units == end.held);
        CHECK(host.native_working_requests().empty());
    });
}

// Three equal orders, sent together, two, three and four away from 100.
std::function<void(Host&)> ladder(double units) {
    return [units](Host& h) {
        if (h.calculations != 1) return;
        const double away = units > 0 ? -1 : 1;
        put(h, order(no::Transact{units}, "one", no::Limit{100 + 2 * away}));
        put(h, order(no::Transact{units}, "two", no::Limit{100 + 3 * away}));
        put(h, order(no::Transact{units}, "three", no::Limit{100 + 4 * away}));
    };
}

void a_ladder_trades_as_far_as_the_money_reaches() {
    // 50 * 98 = 4,900. 100 * 97 = 9,700 fits 10,000 - 50 = 9,950.
    // 150 * 96 = 14,400 does not fit 10,000 - 50 * 2 - 50 * 1 = 9,850.
    play("a long ladder", funded(1), {100, 98, 97, 96}, ladder(50),
         {{{"one", 98}, {"two", 97}}, {"three"}, 100});
    // 50 * 102 = 5,100. 100 * 103 = 10,300 does not fit 10,000 - 50 = 9,950,
    // nor 100 * 104 = 10,400 the 10,000 - 50 * 2 = 9,900 behind it.
    play("a short ladder", funded(1), {100, 102, 103, 104}, ladder(-50),
         {{{"one", 102}}, {"two", "three"}, -50});

    auto sides = spec("ladder-of-two-margins");
    auto& margin = sides.margin.emplace();
    margin.initial_long = .5;
    margin.initial_short = 1;
    // 80 * 98 / 2 = 3,920. 160 * 97 / 2 = 7,760 fits 10,000 - 80 = 9,920.
    // 240 * 96 / 2 = 11,520 does not fit 10,000 - 80 * 2 - 80 * 1 = 9,760.
    play("a long ladder at a half", sides, {100, 98, 97, 96}, ladder(80),
         {{{"one", 98}, {"two", 97}}, {"three"}, 160});
    // 80 * 102 = 8,160. 160 * 103 = 16,480 does not fit 10,000 - 80 = 9,920,
    // nor 160 * 104 = 16,640 the 10,000 - 80 * 2 = 9,840 behind it.
    play("a short ladder at the full price", sides, {100, 102, 103, 104}, ladder(-80),
         {{{"one", 102}}, {"two", "three"}, -80});
}

void a_sale_frees_the_money_for_the_next_entry() {
    enum class Between { Nothing, AtAPrice, AtMarket };
    // Sixty are held at 100. The next sixty wait two away from there.
    const auto orders = [](double side, Between between) {
        return [=](Host& h) {
            if (h.calculations == 1) put(h, order(no::Transact{60 * side}, "first"));
            if (h.calculations != 2) return;
            if (between == Between::AtAPrice)
                put(h, order(no::Transact{-60 * side}, "out", no::Limit{100 + side}));
            if (between == Between::AtMarket) put(h, order(no::Transact{-60 * side}, "out"));
            if (between == Between::AtMarket) put(h, order(no::Transact{60 * side}, "second"));
            else put(h, order(no::Transact{60 * side}, "second", no::Limit{100 - 2 * side}));
        };
    };
    // 60 * 98 = 5,880 fits 10,000 + 60. Sent together at 100, 60 * 100 = 6,000 fits 10,000.
    play("a sale at 101 frees the money", funded(1), {100, 100, 101, 98}, orders(1, Between::AtAPrice),
         {{{"first", 100}, {"out", 101}, {"second", 98}}, {}, 60});
    play("a sale at market frees the money", funded(1), {100, 100}, orders(1, Between::AtMarket),
         {{{"first", 100}, {"out", 100}, {"second", 100}}, {}, 60});
    // 60 * 102 = 6,120 fits 10,000 + 60.
    play("a purchase at 99 frees the money", funded(1), {100, 100, 99, 102}, orders(-1, Between::AtAPrice),
         {{{"first", 100}, {"out", 99}, {"second", 102}}, {}, -60});
    play("a purchase at market frees the money", funded(1), {100, 100}, orders(-1, Between::AtMarket),
         {{{"first", 100}, {"out", 100}, {"second", 100}}, {}, -60});

    // 120 * 98 = 11,760 and 120 * 102 = 12,240 do not fit 10,000 - 60 * 2 = 9,880.
    play("nothing sold before the second purchase", funded(1), {100, 100, 101, 98},
         orders(1, Between::Nothing), {{{"first", 100}}, {"second"}, 60});
    play("nothing bought before the second sale", funded(1), {100, 100, 99, 102},
         orders(-1, Between::Nothing), {{{"first", 100}}, {"second"}, -60});
}

void a_loss_since_the_call_counts() {
    // Both are sent at 100, where a hundred units need all there is.
    const auto orders = [](double side, double more) {
        return [=](Host& h) {
            if (h.calculations != 1) return;
            put(h, order(no::Transact{60 * side}, "first"));
            put(h, order(no::Transact{more * side}, "second", no::Limit{100 - 5 * side}));
        };
    };
    // Sixty units have lost 5 each: 9,700 are left. 100 * 95 = 9,500 fits.
    play("forty more at 95", funded(1), {100, 95}, orders(1, 40),
         {{{"first", 100}, {"second", 95}}, {}, 100});
    // 105 * 95 = 9,975 does not.
    play("forty-five more at 95", funded(1), {100, 95}, orders(1, 45), {{{"first", 100}}, {"second"}, 60});
    // 100 * 105 = 10,500 and 105 * 105 = 11,025 do not.
    play("forty more at 105", funded(1), {100, 105}, orders(-1, 40), {{{"first", 100}}, {"second"}, -60});
    play("forty-five more at 105", funded(1), {100, 105}, orders(-1, 45),
         {{{"first", 100}}, {"second"}, -60});
}

void a_turn_pays_only_for_what_it_leaves() {
    // A turn names what it leaves. A plain order over the sixty held leaves the rest.
    const auto orders = [](double side, double leaves, bool named) {
        return [=](Host& h) {
            if (h.calculations == 1) put(h, order(no::Transact{60 * side}, "old"));
            if (h.calculations != 2) return;
            const no::Stop stop{100 - 3 * side};
            if (named) put(h, turn(-leaves * side, stop));
            else put(h, order(no::Transact{-(60 + leaves) * side}, "turn", stop));
        };
    };
    for (const bool named : {true, false}) {
        // Sixty units have lost 3 each: 9,820 are left. 90 * 97 = 8,730 fits.
        play("a turn to ninety short", funded(1), {100, 100, 97}, orders(1, 90, named),
             {{{"old", 100}, {"turn", 97}}, {}, -90});
        // 110 * 97 = 10,670 does not, and the sixty stay.
        play("a turn to a hundred and ten short", funded(1), {100, 100, 97}, orders(1, 110, named),
             {{{"old", 100}}, {"turn"}, 60});
        // 90 * 103 = 9,270 fits. 110 * 103 = 11,330 does not.
        play("a turn to ninety long", funded(1), {100, 100, 103}, orders(-1, 90, named),
             {{{"old", 100}, {"turn", 103}}, {}, 90});
        play("a turn to a hundred and ten long", funded(1), {100, 100, 103}, orders(-1, 110, named),
             {{{"old", 100}}, {"turn"}, -60});
    }
}

struct Way {
    const char* label;
    no::Trigger trigger;
    double price;
};

// side is 1 for an old long and -1 for an old short.
void whole_or_not_at_all(const Way& way, const NativeRunSpec& setup, double target, double side) {
    const int before = failures;
    test(way.label, [&] {
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(2 * side, "old"));
            if (h.calculations == 2) put(h, turn(-target * side, way.trigger));
        };
        run(host, setup, {100, 100, 98, 102, 100});
        completed(host);
        // expectation corrected: refused when it was sent -> refused at its
        // fill, because the money is asked there. At 98 the smallest target
        // fits and trades: 101 * 98 = 9,898, and the account has 9,996 or
        // 10,004 with the two old units at 98.
        const bool fits = target == 101 && way.price == 98;
        CHECK(host.physical_position().signed_units == (fits ? -target * side : 2 * side));
        CHECK(host.rows().size() == std::size_t(fits));
        const auto refused = events<no::MatchRejectedEvent>(host);
        REQUIRE(refused.size() == std::size_t(!fits));
        if (!fits) CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    });
    if (failures != before) std::printf("  from %g to %g\n", 2 * side, -target * side);
}

void every_turn_beyond_the_money() {
    auto modelled = spec("turn-beyond-model");
    modelled.margin = NativeMarginModel{.5, .5, .5, .5, 1};
    auto full = spec("turn-beyond-full-model");
    full.margin = NativeMarginModel{1, 1, 1, 1, 1};
    // Even at 98, full margin needs 150 * 98 = 14,700 or 250 * 98 = 24,500.
    // With a point value of one and no fees, two old units leave at most 10,000 + 2 * 2.
    const struct {
        NativeRunSpec setup;
        double target;
    } cases[]{{funded(1), 101}, {funded(1), 150}, {funded(1), 250}, {funded(.5), 250},
              {modelled, 250}, {full, 150}, {full, 250}};
    for (const double side : {1., -1.}) {
        const double behind = 100 - 2 * side, ahead = 100 + 2 * side;
        const Way ways[]{{"turn at market", no::Market{}, 100},
                         {"turn by a stop", no::Stop{behind}, behind},
                         {"turn by a limit", no::Limit{ahead}, ahead},
                         {"turn by a stop-limit", no::StopLimit{behind, 100 - 3 * side}, behind}};
        for (const auto& way : ways)
            for (const auto& row : cases) whole_or_not_at_all(way, row.setup, row.target, side);
    }
}

void a_target_the_money_just_carries_trades() {
    for (const double side : {1., -1.}) {
        for (const double fraction : {1., .5}) {
            // 100 * 100 * 1 and 200 * 100 * 0.5 are all there is.
            const double target = 100 / fraction;
            Host host;
            host.calculation = [&](Host& h) {
                if (h.calculations == 1) put(h, tx(2 * side, "old"));
                if (h.calculations == 2) put(h, turn(-target * side));
            };
            run(host, funded(fraction), {100, 100});
            completed(host);
            CHECK(host.physical_position().signed_units == -target * side);
        }
    }
}

void the_old_stop_goes_on_working() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(2, "old"));
        if (h.calculations != 2) return;
        auto guard = reduce(2, "guard");
        guard.trigger = no::Stop{95};
        put(h, guard);
        put(h, turn(-150));
    };
    run(host, funded(1), {100, 100, 95});
    completed(host);
    // expectation corrected: refused when it was sent -> refused at its fill,
    // because the money is asked there.
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().request().label == "turn");
    CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().request().label == "guard" && fills.back().resolved_price == 95);
    CHECK(host.physical_position().signed_units == 0);
    // Two units lose 5 each.
    near(host.balance(), 10000 - 2 * 5);
}

// docs/pages/native-engine.md: "A refused replacement leaves the original order
// working with its priority and children."
void a_refused_replacement_keeps_the_order() {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(2, "old"));
        if (h.calculations != 2) return;
        const auto first = put(h, turn(-50, no::Limit{102}));
        // 15,300 sells 153 units at the call's 100. 151 stay short, and
        // 151 * 100 = 15,100.
        // expectation corrected: a turn to 150 -> a frozen size, because
        // the call asks for the money of a size frozen there and of no other.
        const auto change = h.replace(first, order(frozen(-1, 15300), "turn", no::Limit{102}));
        CHECK(change.status == no::ReplaceStatus::ReplaceRejected);
        CHECK(change.reason == no::RequestRejectReason::PlacementAdmission);
        CHECK(!change.successor && h.native_working_request(first));
    };
    run(host, funded(1), {100, 100, 102});
    completed(host);
    CHECK(host.physical_position().signed_units == -50);
}

// docs/pages/native-engine.md: "The kernel asks for the money after the host,
// and only `AdmitWithHostMargin` covers a shortfall".
void the_host_is_asked_and_can_cover_it() {
    for (const auto answer : {NativePrecommitVerdict::Admit, NativePrecommitVerdict::AdmitWithHostMargin}) {
        const bool covered = answer == NativePrecommitVerdict::AdmitWithHostMargin;
        for (const double old : {2., 0.}) {
            TermsHost host;
            int asked = 0;
            host.validator = [&](const NativePrecommitView& view) {
                // expectation corrected: asked at the call -> asked at the fill,
                // because a stated size is asked for its money there. The view
                // names its order.
                CHECK(view.definition);
                if (view.inspected_opened_units != -150) return NativePrecommitVerdict::Admit;
                ++asked;
                CHECK(view.account.signed_units_after == -150);
                return answer;
            };
            host.calculation = [&](Host& h) {
                if (h.calculations == 1 && old != 0) put(h, tx(old, "old"));
                if (h.calculations == 2) put(h, turn(-150));
            };
            run(host, funded(1), {100, 100});
            completed(host);
            // A flat book has nothing to turn, so there the order ends at its turn, unasked.
            CHECK(asked == (old != 0 ? 1 : 0));
            CHECK(host.physical_position().signed_units == (covered && old != 0 ? -150 : old));
        }
    }
}

// docs/pages/native-engine.md: "A size frozen at the call [...] is asked twice"
// and "The host is asked at the fill alone".
// expectation corrected: asked at the call as well, where a cover let the order
// stand and trade 101 units -> not asked, and refused there, because the host
// is asked before a fill and never at a call, as in version 1.16.0.
void a_frozen_size_is_asked_at_the_call_and_at_its_fill() {
    for (const auto answer : {NativePrecommitVerdict::Admit, NativePrecommitVerdict::AdmitWithHostMargin}) {
        for (const double side : {1., -1.}) {
            TermsHost host;
            std::vector<std::string> asked;
            host.validator = [&](const NativePrecommitView& view) {
                asked.push_back(view.definition ? view.definition->request.label : "no order");
                return answer;
            };
            host.calculation = [&](Host& h) {
                // 10,100 buys 101 units at 100. The account has 10,000.
                expect_placement_refusal(h, order(frozen(side, 10100), "frozen"));
            };
            run(host, funded(1), {100});
            completed(host);
            CHECK(asked.empty());
            CHECK(host.physical_position().signed_units == 0);
        }
    }

    // Alone each order fits at the call. Sixty units at a price of their own
    // are held when the frozen sixty, 6,000 at the call's 100, reach theirs.
    const auto orders = [](double side) {
        return [=](Host& h) {
            if (h.calculations != 1) return;
            put(h, order(no::Transact{60 * side}, "first", no::Limit{100 - 2 * side}));
            put(h, order(frozen(side, 6000), "frozen", no::Limit{100 - 3 * side}));
        };
    };
    // 120 * 97 = 11,640 and 120 * 103 = 12,360 do not fit 10,000 - 60 = 9,940.
    play("a frozen purchase after another", funded(1), {100, 98, 97}, orders(1),
         {{{"first", 98}}, {"frozen"}, 60});
    play("a frozen sale after another", funded(1), {100, 102, 103}, orders(-1),
         {{{"first", 102}}, {"frozen"}, -60});

    // A host that takes the money on itself is asked at each fill.
    for (const double side : {1., -1.}) {
        TermsHost host;
        std::vector<std::string> asked;
        host.validator = [&](const NativePrecommitView& view) {
            asked.push_back(view.definition->request.label);
            return NativePrecommitVerdict::AdmitWithHostMargin;
        };
        host.calculation = orders(side);
        run(host, funded(1), {100, 100 - 2 * side, 100 - 3 * side});
        completed(host);
        CHECK((asked == std::vector<std::string>{"first", "frozen"}));
        CHECK(host.physical_position().signed_units == 120 * side);
    }
}

}  // namespace

int main() {
    test("the link carries the whole target", the_link_carries_the_whole_target);
    a_ladder_trades_as_far_as_the_money_reaches();
    a_sale_frees_the_money_for_the_next_entry();
    a_loss_since_the_call_counts();
    a_turn_pays_only_for_what_it_leaves();
    every_turn_beyond_the_money();
    test("a target the money just carries trades", a_target_the_money_just_carries_trades);
    test("the old stop goes on working", the_old_stop_goes_on_working);
    test("a refused replacement keeps the order", a_refused_replacement_keeps_the_order);
    test("the host is asked and can cover it", the_host_is_asked_and_can_cover_it);
    test("a frozen size is asked twice", a_frozen_size_is_asked_at_the_call_and_at_its_fill);
    std::printf("test_native_turn_beyond_money: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
