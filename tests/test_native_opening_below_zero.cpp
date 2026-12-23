// SPDX-License-Identifier: Apache-2.0
// "At a price at or below zero an opening is not asked for money, its fee included, whatever
// the account holds. The fee is booked as always and can take the account below zero."
// (docs/pages/native-engine.md, "Opening admission"). Recorded on TradingView, with an
// account far below zero as well.
//
// Red before: the price counted without its sign, so a unit at -5 asked for 5.
#include "native_seeded_fixture.hpp"

#include <cstdio>

using namespace r4_test;

namespace {

struct Row {
    const char* name;
    double units, price, account;  // account: what it holds when the order is sent
    double held;                   // units from before, at the same price
    NativeFeeKind kind;
    double fee, ticket;            // as declared, and what the order pays
    bool trades;
};

void an_opening_at_its_price(const Row& row, double side) {
    auto setup = spec("opening-below-zero", row.fee);
    setup.initial_capital = 10;
    setup.initial_margin_fraction = 1;
    setup.fee_kind = row.kind;
    setup.legacy_tolerance = NativeFeedTolerance::BatchStructuralBars;  // takes bars below zero
    Host host;
    host.calculation = [&](Host& h) {
        if (row.account != 10) {  // one unit loses the difference
            h.seed(1, 10 - row.account, 1000);
            h.seed(-1, 0, 1001);
        }
        if (row.held) h.seed(row.held * side, row.price, 1002);
        CHECK(h.native_marked_equity(row.price) == row.account);
        put(h, tx(row.units * side));
    };
    run(host, setup, {row.price});
    completed(host);

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto refused = events<no::MatchRejectedEvent>(host);
    REQUIRE(fills.size() == std::size_t(row.trades) && refused.size() == std::size_t(!row.trades));
    if (row.trades) CHECK(fills[0].current_ticket == row.ticket);
    else CHECK(refused[0].reason == no::MatchRejectReason::InitialMargin);
    const double opened = row.trades ? row.units : 0, paid = row.trades ? row.ticket : 0;
    CHECK(host.physical_position().signed_units == side * (row.held + opened));
    CHECK(host.native_marked_equity(row.price) == row.account - paid);
}

}  // namespace

int main() {
    constexpr auto order = NativeFeeKind::CashPerExecution, percent = NativeFeeKind::Percent;
    const Row rows[] = {
        {"one unit at -5, the account at -1000", 1, -5, -1000, 0, order, 0, 0, true},
        {"one unit at 0, the account at -1000", 1, 0, -1000, 0, order, 0, 0, true},
        {"one unit at 5, the account at -1000", 1, 5, -1000, 0, order, 0, 0, false},
        // 60 * 5 = 300, more than the account has.
        {"sixty units at -5, the account at 10", 60, -5, 10, 0, order, 0, 0, true},
        {"sixty units at 5, the account at 10", 60, 5, 10, 0, order, 0, 0, false},
        {"sixty more at -5", 60, -5, 10, 60, order, 0, 0, true},
        {"one unit at -5 with a fee of 20", 1, -5, 10, 0, order, 20, 20, true},
        // Ten percent of 60 * -5 is a credit.
        {"sixty units at -5 with a fee of 10 percent", 60, -5, 10, 0, percent, 10, -30, true},
    };
    for (const auto& row : rows) {
        for (const double side : {1., -1.}) {
            const int before = failures;
            test(row.name, [&] { an_opening_at_its_price(row, side); });
            if (failures != before) std::printf("  %s\n", side > 0 ? "bought" : "sold");
        }
    }
    std::printf("test_native_opening_below_zero: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
