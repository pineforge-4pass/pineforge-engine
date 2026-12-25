// SPDX-License-Identifier: Apache-2.0
// The money asked at the call: NativeOrderRules::money_at_call. What the money
// doesn't carry is refused there. What stands keeps the highest price up to
// which the equity carries it at the rate of its call, and above that one its
// fill is refused.
//
// docs/pages/native-engine.md, "The money at the call". A row that runs without
// the word as well shows what the word changes there.
//
// Every account has 10,000 at an initial margin of 1 and pays no fee, unless a
// row says more. So a hundred units at 100 are all it carries.
//
// Red before: there was no such word. The money of a program was asked at the
// fill, with the fee, at the price and the rate there.
#include "native_terms_fixture.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>
#include <vector>

using namespace r4_test;
using namespace r4_terms;

namespace {

constexpr std::int64_t minute = 60000;

NativeRunSpec account(bool at_call = true) {
    auto setup = spec("money-at-call");
    setup.initial_margin_fraction = 1;
    setup.order_rules.money_at_call = at_call;
    return setup;
}

// An order sent at a close trades at the next opening.
NativeRunSpec trading_at_the_next_opening() {
    auto setup = account();
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    return setup;
}

no::Request order(no::OrderIntent intent, const char* label, const no::Trigger& trigger = no::Market{}) {
    return {std::move(intent), label, "", trigger};
}

no::Request sized(double side, double cash, no::SizeTime time) {
    no::Sized size;
    size.side = side > 0 ? no::Side::Long : no::Side::Short;
    size.basis = no::CashValue{cash};
    size.time = time;
    return order(size, "sized");
}

// It waits for a price above the one it is sent at: a stop that buys or a limit that sells.
no::Request waiting(double units, double price) {
    return order(no::Transact{units}, "open",
                 units > 0 ? no::Trigger{no::Stop{price}} : no::Trigger{no::Limit{price}});
}

// How many fills were refused, all of them for the money.
std::size_t refused(const Host& host) {
    const auto rows = events<no::MatchRejectedEvent>(host);
    for (const auto& row : rows) CHECK(row.reason == no::MatchRejectReason::InitialMargin);
    return rows.size();
}

// A run whose rate changes. The first bars can be the warm-up of a run that gets the others
// one by one.
void play(Host& host, const NativeRunSpec& setup, const NativeFxCurve& curve,
          std::initializer_list<double> prices, int warmup = 0) {
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    REQUIRE(host.configure_native_fx_curve(curve).status == NativeSetupStatus::Applied);
    std::vector<Bar> bars;
    for (const double p : prices) bars.push_back({p, p, p, p, 1, T + std::int64_t(bars.size()) * minute});
    if (!warmup) {
        host.run(bars.data(), int(bars.size()));
        return completed(host);
    }
    REQUIRE(host.stream_begin(bars.data(), warmup, "1", "1"));
    for (auto i = std::size_t(warmup); i < bars.size(); ++i) REQUIRE(host.stream_push_bar(bars[i]));
    REQUIRE(host.stream_end());
    completed(host);
}

// 101 * 100 = 10,100. The order behind the refused one has the number that it has without it.
void a_call_beyond_the_money_is_refused() {
    for (const double side : {1., -1.}) {
        std::uint64_t number[2]{};
        for (const bool beyond : {false, true}) {
            Host host;
            host.calculation = [&](Host& h) {
                if (h.calculations != 1) return;
                if (beyond) expect_placement_refusal(h, tx(101 * side, "beyond"));
                number[beyond] = expect_acceptance(h, tx(100 * side)).incarnation;
            };
            run(host, account(), {100});
            completed(host);
            CHECK(refused(host) == 0);
            CHECK(host.physical_position().signed_units == 100 * side);
        }
        CHECK(number[0] != 0 && number[0] == number[1]);
    }
}

// Two units are held. A target of 101 needs 10,100. One of 100 needs 10,000 and reaches up to 100: two
// units close and a hundred open. A close of one unit that waits ahead of the turn changes nothing. (One of
// both would leave nothing to turn, and the turn would end.)
void a_turn_is_asked_for_its_target() {
    for (const double side : {1., -1.}) for (const bool closed : {false, true})
    for (const double opening : {100., 101.}) {
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(2 * side, "old"));
            if (h.calculations != 2) return;
            if (closed) put(h, reduce(1));
            expect_placement_refusal(h, order(no::ReverseTo{-101 * side}, "turn"));
            put(h, order(no::ReverseTo{-100 * side}, "turn"));
        };
        run(host, trading_at_the_next_opening(), {100, 100, opening});
        completed(host);
        const bool trades = opening == 100;
        CHECK(refused(host) == std::size_t(!trades));
        CHECK(host.physical_position().signed_units == side * (trades ? -100 : closed ? 1 : 2));
    }
}

// At a margin of a half 200 units are held from 100. They have lost 5 each, and 9,000 are left.
// 190 units need 190 * 95 / 2 = 9,025 or 190 * 105 / 2 = 9,975, and 170 need 8,075 or 8,925.
void a_smaller_position_has_to_fit_as_well() {
    for (const double side : {1., -1.}) {
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, tx(200 * side));
            if (h.calculations != 2) return;
            expect_placement_refusal(h, tx(-10 * side, "less"));
            put(h, tx(-30 * side, "much less"));
            // A close isn't asked.
            put(h, reduce(10));
        };
        auto setup = account();
        setup.initial_margin_fraction = .5;
        run(host, setup, {100, 100 - 5 * side});
        completed(host);
        CHECK(refused(host) == 0);
        CHECK(host.physical_position().signed_units == 160 * side);
    }
}

// Each of the two calls finds an empty position, and 60 * 100 = 6,000 fits.
void orders_that_wait_are_not_counted() {
    for (const double side : {1., -1.}) {
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations != 1) return;
            put(h, tx(60 * side, "one"));
            put(h, tx(60 * side, "two"));
        };
        run(host, account(), {100});
        completed(host);
        CHECK(refused(host) == 0);
        CHECK(host.physical_position().signed_units == 120 * side);
    }
}

// A hundred units at 100 leave nothing for the fee of 1. Without the word a size frozen at the
// call is refused there, and the others at their fill.
void the_fee_is_not_counted() {
    enum class Way { Units, AtOnce, Frozen };
    for (const double side : {1., -1.}) {
        for (const auto way : {Way::Units, Way::AtOnce, Way::Frozen}) {
            for (const bool at_call : {false, true}) {
                Host host;
                host.calculation = [&](Host& h) {
                    if (h.calculations != 1) return;
                    if (way == Way::Frozen) {
                        const auto frozen = sized(side, 10000, no::SizeTime::AtAcceptance);
                        if (at_call) put(h, frozen);
                        else expect_placement_refusal(h, frozen);
                        return;
                    }
                    const auto target = put(h, tx(100 * side));
                    if (way != Way::AtOnce) return;
                    const auto result = h.execute_current(command(target));
                    CHECK(std::holds_alternative<no::ExecutionAppliedEvent>(result) == at_call);
                };
                auto setup = account(at_call);
                setup.fee_value = 1;
                run(host, setup, {100});
                completed(host);
                CHECK(refused(host) == std::size_t(!at_call && way != Way::Frozen));
                CHECK(host.physical_position().signed_units == (at_call ? 100 * side : 0));
            }
        }
    }
}

// Two hundred units at 50 are all that 10,000 carries, so they trade up to 50. Above it the host,
// which would cover a shortfall, isn't asked. The cancel group ends with the order either way.
void nothing_trades_above_the_highest_price() {
    for (const double side : {1., -1.}) {
        for (const double opening : {49., 50., 51.}) {
            const bool trades = opening <= 50;
            TermsHost host;
            host.validator = [](const NativePrecommitView&) {
                return NativePrecommitVerdict::AdmitWithHostMargin;
            };
            host.calculation = [&](Host& h) {
                if (h.calculations != 1) return;
                auto open = tx(200 * side);
                open.group = no::Member{1, 1, no::GroupEffect::Cancel};
                put(h, open);
                auto other = order(no::Transact{side}, "other", no::Limit{side > 0 ? 10. : 1000.});
                other.group = no::Member{1, 2, no::GroupEffect::Cancel};
                put(h, other);
            };
            run(host, trading_at_the_next_opening(), {50, opening});
            completed(host);
            CHECK(host.validator_calls == int(trades));
            CHECK(refused(host) == std::size_t(!trades));
            CHECK(host.physical_position().signed_units == (trades ? 200 * side : 0));
            const auto ends = events<no::CancelledEvent>(host);
            REQUIRE(ends.size() == 1);
            CHECK(ends[0].request().label == "other" && ends[0].reason == no::CancelReason::Group);
            REQUIRE(ends[0].cause);
            CHECK(ends[0].cause->ordinal
                  == (trades ? events<no::ExecutionAppliedEvent>(host).at(0).ordinal
                             : events<no::MatchRejectedEvent>(host).at(0).ordinal));
        }
    }
}

// Before the first price the call knows the capital alone: a hundred units reach up to 100.
void a_call_before_the_first_price_keeps_its_highest_price() {
    for (const double side : {1., -1.}) {
        for (const double first : {100., 101.}) {
            Host host;
            host.beginning = [&](Host& h) { put(h, tx(100 * side)); };
            run(host, account(), {first});
            completed(host);
            CHECK(refused(host) == std::size_t(first > 100));
            CHECK(host.physical_position().signed_units == (first > 100 ? 0 : 100 * side));
        }
    }
}

// One unit trades inside a bar that opens and closes at 100, and its notice sends more. The price there
// is the one of the fill. Buying at 104, 97 * 104 = 10,088 is too much and 96 * 104 = 9,984 fits, and
// both would fit at 100. Selling at 96, 105 * 96 = 10,080 is too much and 104 * 96 = 9,984 fits. The
// close at 100 is above what those 104 units reach up to. The same number of units fits on the other
// side, where the notice turns the position. The turn closes the unit that has just traded.
void a_call_in_a_notice_is_asked_at_the_price_of_the_fill() {
    const struct {
        double side, stop, more; // one unit above `more` is refused
        bool trades;
    } rows[]{{1, 104, 95, true}, {-1, 96, 103, false}};
    for (const auto& row : rows) for (const bool turns : {false, true}) {
        const auto up_to = [&](double more, const char* label) {
            return turns ? order(no::ReverseTo{-row.side * (1 + more)}, label) : tx(more * row.side, label);
        };
        Host host;
        host.calculation = [&](Host& h) {
            if (h.calculations == 1) put(h, order(no::Transact{row.side}, "one", no::Stop{row.stop}));
        };
        host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
            if (h.notified.size() != 1) return;
            CHECK(fill.resolved_price == row.stop);
            expect_placement_refusal(h, up_to(row.more + 1, "too much"));
            put(h, up_to(row.more, "more"));
        };
        REQUIRE(host.configure_native(account()).status == NativeSetupStatus::Applied);
        const Bar bars[]{{100, 100, 100, 100, 1, T}, {100, 110, 85, 100, 1, T + minute}};
        host.run(bars, 2);
        completed(host);
        CHECK(refused(host) == std::size_t(!row.trades));
        const double fits = (turns ? -1 : 1) * (1 + row.more);
        CHECK(host.physical_position().signed_units == row.side * (row.trades ? fits : 1));
    }
}

struct Rates {
    double call, fill;
};

// A hundred units wait for 105, and the rate changes behind their call. At a rate of 0.9 the money
// reaches up to 10,000 / (100 * 0.9) = 111.1, and at 1 up to 100. At the fill 105 * 100 = 10,500
// are needed at 1, and 9,450 at 0.9.
void the_rate_of_the_call_counts() {
    for (const double side : {1., -1.}) {
        for (const auto rates : {Rates{.9, 1}, Rates{1, .9}}) {
            for (const bool at_call : {true, false}) {
                const bool trades = (at_call ? rates.call : rates.fill) < 1;
                // In one piece, and with the call in the warm-up of a run that gets its other bars
                // one by one.
                for (const int warmup : {0, 1}) {
                    Host host;
                    host.calculation = [&](Host& h) {
                        if (h.calculations != 1) return;
                        const auto open = waiting(100 * side, 105);
                        if (at_call && !trades) expect_placement_refusal(h, open);
                        else put(h, open);
                    };
                    auto setup = account(at_call);
                    setup.account_fx = rates.call;
                    setup.fee_kind = NativeFeeKind::Percent;
                    setup.fee_value = 1;
                    // The first close has the moment of the second bar.
                    play(host, setup, {{T + 2 * minute}, {rates.fill}}, {100, 100, 105}, warmup);
                    CHECK(refused(host) == std::size_t(!at_call && !trades));
                    const auto fills = events<no::ExecutionAppliedEvent>(host);
                    REQUIRE(fills.size() == std::size_t(trades));
                    if (!trades) continue;
                    CHECK(fills[0].resolved_price == 105);
                    // One percent of 10,500, booked at the rate of the fill.
                    near(fills[0].current_ticket, 105 * rates.fill);
                }
            }
        }
    }
}

// A hundred units are sent at a rate of 0.9 and wait for 105. They reach up to 111.1. At the
// replace the rate is 1, and they reach up to 100. The bar behind it opens at 105.
void a_replacement_is_asked_anew() {
    for (const double side : {1., -1.}) {
        // A price of 104 is refused, and the first order stands and trades. A price of 100 is
        // taken, and 105 is above what this one has.
        for (const double price : {104., 100.}) {
            const bool taken = price == 100;
            Host host;
            no::RequestHandle first;
            host.calculation = [&](Host& h) {
                if (h.calculations == 1) first = put(h, waiting(100 * side, 105));
                if (h.calculations != 2) return;
                const auto change = h.replace(first, waiting(100 * side, price));
                CHECK(change.status == (taken ? no::ReplaceStatus::Replaced : no::ReplaceStatus::ReplaceRejected));
                CHECK(taken || change.reason == no::RequestRejectReason::PlacementAdmission);
                CHECK(h.native_working_request(first).has_value() == !taken);
            };
            auto setup = account();
            setup.account_fx = .9;
            play(host, setup, {{T + 2 * minute}, {1}}, {99, 99, 105});
            CHECK(refused(host) == std::size_t(taken));
            CHECK(host.physical_position().signed_units == (taken ? 0 : 100 * side));
        }
    }
}

// In the last digit 3 * 5.49 is 16.47, but a third of 16.47 lies below 5.49. 3 * 1.1 lies above
// 3.3, but 3.3 buys three units at 1.1.
void a_price_that_the_money_just_carries_trades() {
    for (const double side : {1., -1.}) {
        const struct {
            double capital, here, opening;
            no::Request request;
        } rows[]{{16.47, 5.49, 5.49, tx(3 * side)},
                 {16.47, 5, 5.49, waiting(3 * side, 5.49)},
                 {3.3, 1.1, 1.1, sized(side, 3.3, no::SizeTime::AtAcceptance)}};
        for (const auto& row : rows) {
            Host host;
            host.calculation = [&](Host& h) {
                if (h.calculations == 1) put(h, row.request);
            };
            auto setup = trading_at_the_next_opening();
            setup.initial_capital = row.capital;
            run(host, setup, {row.here, row.opening});
            completed(host);
            CHECK(refused(host) == 0);
            CHECK(host.physical_position().signed_units == 3 * side);
        }
    }
}

// The fee is 1. What spends 10,000 at the fill doesn't fit there, and neither do a hundred units
// that the host gives. The word changes nothing for either.
void a_size_known_only_at_the_fill_is_asked_there() {
    const struct {
        double cash, units; // the money of a size, or the units that the host gives
        double opened;
    } rows[]{{10000, 0, 0}, {5000, 0, 50}, {0, 100, 0}, {0, 99, 99}};
    for (const double side : {1., -1.}) {
        for (const auto& row : rows) {
            for (const bool at_call : {false, true}) {
                TermsHost host;
                if (row.units != 0)
                    host.resolver = [&](const NativeExecutionTermsFacts& facts) {
                        return no::ExecutionTerms{facts.default_resolved_price, row.units,
                                                  no::OpeningShape::Transact};
                    };
                host.calculation = [&](Host& h) {
                    if (h.calculations != 1) return;
                    put(h, row.units != 0 ? host_open(side > 0 ? no::Side::Long : no::Side::Short)
                                          : sized(side, row.cash, no::SizeTime::AtMatch));
                };
                auto setup = account(at_call);
                setup.fee_value = 1;
                run(host, setup, {100});
                completed(host);
                CHECK(refused(host) == std::size_t(row.opened == 0));
                CHECK(host.physical_position().signed_units == row.opened * side);
            }
        }
    }
}

// 10,000 buys two hundred units at 50, and they reach up to 50. The host gives another size at the
// fill, at 100, and there a hundred units fit and one more doesn't.
void a_size_that_the_host_gives_at_the_fill_is_asked_there() {
    for (const double side : {1., -1.}) {
        for (const double units : {100., 101.}) {
            TermsHost host;
            host.resolver = [&](const NativeExecutionTermsFacts& facts) {
                return no::ExecutionTerms{facts.default_resolved_price, units, no::OpeningShape::Transact};
            };
            host.calculation = [&](Host& h) {
                if (h.calculations == 1) put(h, sized(side, 10000, no::SizeTime::AtAcceptance));
            };
            run(host, trading_at_the_next_opening(), {50, 100});
            completed(host);
            CHECK(refused(host) == std::size_t(units > 100));
            CHECK(host.physical_position().signed_units == (units > 100 ? 0 : 100 * side));
        }
    }
}

}  // namespace

int main() {
    test("a call beyond the money is refused", a_call_beyond_the_money_is_refused);
    test("a turn is asked for its target", a_turn_is_asked_for_its_target);
    test("a smaller position has to fit as well", a_smaller_position_has_to_fit_as_well);
    test("orders that wait aren't counted", orders_that_wait_are_not_counted);
    test("the fee isn't counted", the_fee_is_not_counted);
    test("nothing trades above the highest price", nothing_trades_above_the_highest_price);
    test("a call before the first price", a_call_before_the_first_price_keeps_its_highest_price);
    test("a call in a notice", a_call_in_a_notice_is_asked_at_the_price_of_the_fill);
    test("the rate of the call counts", the_rate_of_the_call_counts);
    test("a replacement is asked anew", a_replacement_is_asked_anew);
    test("a price that the money just carries", a_price_that_the_money_just_carries_trades);
    test("a size known only at the fill", a_size_known_only_at_the_fill_is_asked_there);
    test("a size that the host gives", a_size_that_the_host_gives_at_the_fill_is_asked_there);
    std::printf("test_native_money_at_call: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
