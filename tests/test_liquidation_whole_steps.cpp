#include "native_current_fixture.hpp"

#include <optional>

using namespace r4_test;

namespace {

void check_call(double capital, std::optional<double> step, double expected) {
    auto s = spec("liquidation-whole-steps");
    s.initial_capital = capital;
    s.quantity_grid = step;
    auto& margin = s.margin.emplace();
    margin.initial_long = margin.initial_short = 0.125;
    margin.maintenance_long = margin.maintenance_short = 0.25;
    margin.margin_call_multiple = 3.0;

    // The entry costs 126 in initial margin. At the same price maintenance
    // requires 12 * 84 * 0.25 = 252 and equity still equals capital.
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(12.0));
    };
    run(host, s, {84.0, 84.0});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().closed_units == expected);
}

// Source: docs/pages/native-engine.md: "A margin call sells the shortage times
// `margin_call_multiple`, cut to whole steps and at most what is held. If that
// leaves none, there is no call." 1.16.0 sizes a call the same way.
//
// Twenty units from 100, moved nine against the position. The equity is the
// capital less 20 * 9 = 180, and a quarter of the value is required:
//   short at 109: 20 * 27.25 = 545 against 660.799 - 180 = 480.799,
//                 64.201 / 27.25 = 2.356 units, and 17.644 * 27.25 = 480.799
//   long at 91:   20 * 22.75 = 455 against 581.401 - 180 = 401.401,
//                 53.599 / 22.75 = 2.356 units, and 17.644 * 22.75 = 401.401
// So one call restores the margin exactly. The capital is 1e-11 less, which
// leaves a shortage far below one step of .001 behind it.
// Red before the change: a second call at the same price took one whole unit.
void check_exact_restore(double side, double capital) {
    auto s = spec("exact-restore");
    s.initial_capital = capital - 1e-11;
    s.quantity_grid = 0.001;
    s.margin = NativeMarginModel{0.25, 0.25, 0.25, 0.25, 1};
    Host host;
    host.calculation = [side](Host& h) {
        if (h.calculations == 1) put(h, tx(20 * side));
    };
    const double price = 100 - 9 * side;
    run(host, s, {100, 100, price, price, price});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills.size() == 2);
    REQUIRE(fills.size() > 1);
    near(fills[1].closed_units, 2.356);
    near(host.physical_position().signed_units, 17.644 * side);
}

// "At one price there is one call" (the same page). 100 units at 0.1 need 10, or 5 where half is
// enough. With 9.699999997 the money is there for 96.99999997 of them. As doubles the two sums lie
// a little less than 3.00000003 units apart, because each of them is rounded.
// Red before the change: 3.00000002 were sold, and 0.00000001 more at the same price.
//
// "The last bits alone make no call" (the same page). With 9.999999999000001 the two sums lie
// 0.999998 of a step apart, and four last bits of 10 are 0.000007 of a step.
// Red before the change: 0.00000001 were sold.
//
// "A call that lies that close below its next whole step sells this step as well" (the same page).
// With a step of one unit and the money for 97 of them three are missing. As doubles the two sums
// lie a little less than that apart.
// Red before the change: 2 were sold.
void check_last_bits(double side, double share, double money, double sold,
                     std::optional<double> step = {}) {
    auto s = spec("last-bits");
    s.quantity_grid = step;
    s.initial_capital = share * money;
    s.margin = NativeMarginModel{0, 0, share, share, 1};
    Host host;
    host.calculation = [side](Host& h) {
        if (h.calculations == 1) put(h, tx(100 * side));
    };
    run(host, s, {0.1, 0.1, 0.1, 0.1});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == (sold ? 2u : 1u));
    near(fills.back().closed_units, sold);
    near(host.physical_position().signed_units, (100 - sold) * side);
}

// Eight units at 100, and half their value is required: 400. A step is one
// unit and restores 50.
//   1.6 steps short, 320:       once 1.6 has one whole step, four times 1.6 has six
//   half a step short, 375:     once .5 has no whole step, four times .5 has two
//   a tenth of a step, 395:     four times .1 has none
// One unit sold of 1.6 leaves 7 * 50 = 350 against 320, .6 of a step: no
// second call, and the first trades although a part of the shortage is left.
// Red before the change: 1.6 steps sold two and four, the others one whole unit.
void check_multiple(double side, double capital, double multiple, double expected) {
    auto s = spec("cut-multiple");
    s.initial_capital = capital;
    s.quantity_grid = 1;
    s.margin = NativeMarginModel{0, 0, 0.5, 0.5, multiple};
    Host host;
    host.calculation = [side](Host& h) {
        if (h.calculations == 1) put(h, tx(8 * side));
    };
    run(host, s, {100, 100, 100, 100});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    CHECK(fills.size() == (expected ? 2u : 1u));
    CHECK(host.physical_position().signed_units == (8 - expected) * side);
}

// "At most what is held" (the page sentence above): a call for everything takes all of it, in a
// very large position too. There money of ten digits takes 4150000000.0018 units as
// 4150000000.0017996. A call for no more than those would leave less than one step, and no later
// call could sell that.
//
// 60 a unit carry the opening at 100 on half margin. At the next price 70 a unit are lost.
void check_everything(double side, bool ten_digits) {
    constexpr double units = 4'150'000'000.0018;
    auto s = spec("everything-held");
    s.initial_capital = 60 * units;
    s.quantity_grid = 0.0001;
    s.margin = NativeMarginModel{0.5, 0.5, 0.5, 0.5, 4};
    s.ten_digit_money = ten_digits;
    Host host;
    host.calculation = [side](Host& h) {
        if (h.calculations == 1) put(h, tx(units * side));
    };
    const double price = 100 - 70 * side;
    run(host, s, {100, 100, price, price});
    completed(host);
    CHECK(events<no::ExecutionAppliedEvent>(host).size() == 2);
    CHECK(host.physical_position().signed_units == 0);
}

// "Cut to whole steps" (the same sentence), also where the call has more counts of 0.00000001 than
// a double tells apart. 60000000001 units at 1 need half of that. The capital carries 35000000000.
// Red before the change where the machine's widest number is a double, as on a Mac: the call sold
// 0.00000256 of a unit more or less.
void check_large_call(double side) {
    auto s = spec("large-call");
    s.initial_capital = 17'500'000'000;
    s.quantity_grid = 1;
    s.margin = NativeMarginModel{0, 0, 0.5, 0.5, 1};
    Host host;
    host.calculation = [side](Host& h) {
        if (h.calculations == 1) put(h, tx(60'000'000'001 * side));
    };
    run(host, s, {1, 1, 1, 1});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills.back().closed_units == 25'000'000'001);
    CHECK(host.physical_position().signed_units == 35'000'000'000 * side);
}

}  // namespace

int main() {
    test("default step", [] {
        // 35 / (84 * 0.25) is 1.6666..., and three times that is 5.
        // expectation corrected: 4.99999998 -> 5, because the multiple is taken before the
        // cut to whole steps (the page sentence above), not after it.
        check_call(217.0, std::nullopt, 5.0);
    });
    test("quarter step", [] {
        // The same 5 units are 20 steps of a quarter.
        // expectation corrected: 4.5 -> 5, because the multiple is taken before the cut.
        check_call(217.0, 0.25, 5.0);
    });
    test("exact restore", [] {
        // 42 / (84 * 0.25) is 2, and three times that is 6.
        check_call(210.0, std::nullopt, 200000000.0 * 3.0 * 1e-8);
    });
    test("below one step", [] {
        // 2 / (84 * 0.25) / 0.25 is .38 of a step. Three times that is 1.14, one whole step.
        // expectation corrected: 1 -> 0.25, because a program's call takes no whole unit
        // for a shortage below one step (the page sentence above).
        check_call(250.0, 0.25, 0.25);
    });
    test("exact restore, short, one call", [] { check_exact_restore(-1, 660.799); });
    test("exact restore, long, one call", [] { check_exact_restore(1, 581.401); });
    test("last bits of the two sums, short", [] { check_last_bits(-1, 1, 9.699999997, 3.00000003); });
    test("last bits of the two sums, long", [] { check_last_bits(1, 0.5, 9.699999997, 3.00000003); });
    test("no call of last bits alone, short", [] { check_last_bits(-1, 1, 9.999999999000001, 0); });
    test("no call of last bits alone, long", [] { check_last_bits(1, 0.5, 9.999999999000001, 0); });
    test("last bits of the two sums, whole units, short", [] { check_last_bits(-1, 1, 97 * 0.1, 3, 1); });
    test("last bits of the two sums, whole units, long", [] { check_last_bits(1, 0.5, 97 * 0.1, 3, 1); });
    for (const double side : {1., -1.}) {
        test("1.6 steps short, once", [side] { check_multiple(side, 320, 1, 1); });
        test("1.6 steps short, four times", [side] { check_multiple(side, 320, 4, 6); });
        test("half a step short, once", [side] { check_multiple(side, 375, 1, 0); });
        test("half a step short, four times", [side] { check_multiple(side, 375, 4, 2); });
        test("a tenth of a step short, four times", [side] { check_multiple(side, 395, 4, 0); });
        test("everything held, plain money", [side] { check_everything(side, false); });
        test("everything held, money of ten digits", [side] { check_everything(side, true); });
        test("a call of more than 2^53 counts", [side] { check_large_call(side); });
    }
    return failures == 0 ? 0 : 1;
}
