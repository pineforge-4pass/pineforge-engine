// SPDX-License-Identifier: Apache-2.0
// What a program is told of a margin call: the sale, and the account that the sale leaves
// at its own price. The hook and every name read here are those of a program written for
// 1.16.0.
//
// Source: include/pineforge/native_order.hpp, MarginCallEvent, as in 1.16.0: "`mark` is the
// booked resolved price, `equity` and `required` are the marked equity and the maintenance
// requirement of what is left behind the sale at that price, the fee of the sale taken
// off, `liquidation_price` is the price at which the money of what is left ends (0.0 when
// there is none, as after a call that closes everything), and `position_before` /
// `position_after` are the signed position on either side of the sale."
//
// Red before the change: a program could not override this hook, so that this did not compile.
#include "native_current_fixture.hpp"

#include <vector>

using namespace r4_test;

namespace {

struct Program final : Host {
    std::vector<no::MarginCallEvent> margin_calls;
    // What the program reads itself while it is told.
    double equity = 0, level = 0, units = 0;

    void on_native_margin_call(const no::MarginCallEvent& event) override {
        margin_calls.push_back(event);
        equity = native_marked_equity(event.mark);
        level = native_liquidation_price().value_or(0.0);
        units = physical_position().signed_units;
    }
};

struct Row {
    const char* name;
    double units, price, multiple;
    double sold, equity, required, level;
};

// Twenty units at 100 with 1,115. Every fill costs 15, so 1,100 stand behind the entry. Half
// of what is held is due. The price then goes to `price` and stays there. A call also covers
// its own 15 (docs/pages/native-engine.md, "When equity falls short").
constexpr Row rows[] = {
    // 1,100 - 20 * 25 = 600 is there and 20 * 37.5 = 750 is due. With the 15 of the sale 165
    // are missing, the margin of 4.4 units, and two and a half times that is sold. The other
    // nine need 337.5. Their money ends at 20: 585 - 9 * 55 = 90, half of 180.
    {"a long, a part of it", 20, 75, 2.5, 11, 585, 337.5, 20},
    // Five times 4.4 units is more than is held.
    {"a long, all of it", 20, 75, 5, 20, 585, 0, 0},
    // 1,100 - 20 * 24 = 620 is there and 20 * 62 = 1,240 is due. With the 15 of the sale 635
    // are missing, the margin of 10.2 units. 1.6 times that is bought back, in whole units.
    // The other four need 248. Their money ends at 183.5: 605 - 4 * 59.5 = 367, half of 734.
    {"a short, a part of it", -20, 124, 1.6, 16, 605, 248, 183.5},
    // Four times 10.2 units is more than is held.
    {"a short, all of it", -20, 124, 4, 20, 605, 0, 0},
};

void told(const Row& row) {
    Program h;
    h.calculation = [&](Host& host) {
        if (host.calculations == 1) put(host, tx(row.units, "entry"));
    };
    auto s = spec("margin-call-notice", 15);
    s.initial_capital = 1115;
    s.quantity_grid = 1;
    s.margin = NativeMarginModel{0, 0, .5, .5, row.multiple};
    run(h, s, {100, 100, row.price, row.price});
    completed(h);

    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 2 && h.margin_calls.size() == 1);
    const auto& call = h.margin_calls[0];
    CHECK(call.applied.ordinal == fills[1].ordinal && call.cursor == fills[1].cursor);
    CHECK(call.handle() == fills[1].handle() && call.request().label == fills[1].request().label);
    CHECK(call.definition->origin == no::RequestOrigin::KernelLiquidation);
    CHECK(call.side == (row.units > 0 ? no::Side::Long : no::Side::Short));
    CHECK(call.mark == row.price && call.units == row.sold);
    near(call.equity, row.equity);
    near(call.required, row.required);
    near(call.liquidation_price, row.level);
    CHECK(call.position_before == row.units);
    CHECK(call.position_after == row.units - (row.units > 0 ? row.sold : -row.sold));
    // The program reads the same account while it is told.
    near(h.equity, call.equity);
    near(h.level, call.liquidation_price);
    CHECK(h.units == call.position_after);

    // The journal has the same row.
    const auto kept = events<no::MarginCallEvent>(h);
    REQUIRE(kept.size() == 1);
    CHECK(kept[0].ordinal == call.ordinal && kept[0].equity == call.equity && kept[0].required == call.required);
}

}  // namespace

int main() {
    for (const auto& row : rows) test(row.name, [&] { told(row); });
    std::printf("test_margin_call_notice: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
