// SPDX-License-Identifier: Apache-2.0
// A program reads the best and the worst of its open lots from its own book. The
// account behind its orders keeps the last price and never goes over the lots
// for them: not at a price, not at a fill, however long the lots are held. Nor
// does it add them up behind a fill when nothing reads the equity there.
#include "native_current_fixture.hpp"
#include <pineforge/order_action.hpp>
#include "../src/native_execution_consumer.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;
using order_action::TradeWork;

namespace {

// Three lots from 101, a cut of all three halfway, the rest before the end.
// Every bar has 100, 103, 98 and 101: two points for a long lot and three
// against it.
std::uint64_t program(int count, bool quiet, bool margin) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) bars.push_back({100, 103, 98, 101, 1, T + int64_t(i) * 60000});
    Host host;
    auto& consumer = NativeExecutionConsumer::bound(host);
    host.calculation = [&](Host& h) {
        if (h.calculations == 1)
            for (const double units : {1., 2., 3.}) put(h, tx(units));
        if (h.calculations == count / 2) {
            const auto lots = h.native_open_lots(101);
            REQUIRE(lots.size() == 3);
            for (const auto& lot : lots) {
                near(lot.favorable_excursion, 2 * lot.signed_units);
                near(lot.adverse_excursion, 3 * lot.signed_units);
            }
            put(h, reduce(5));
        }
        if (h.calculations == count - 2) put(h, flat());
        if (h.calculations == count) CHECK(h.lots().empty() && h.rows().size() == 4);
    };
    auto setup = spec("account-lot-walk");
    if (margin) setup.margin = NativeMarginModel{.25, .25, .25, .25, 1};
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    consumer.set_quiet_point_match(quiet);
    TradeWork work;
    {
        struct Borrowed {
            TradeWork* before;
            ~Borrowed() { TradeWork::active = before; }
        } borrowed{std::exchange(TradeWork::active, &work)};
        host.run(bars.data(), count);
    }
    completed(host);
    CHECK(quiet == (consumer.quiet_points() > 0));
    return work.lot_looks;
}

// Three lots of two units, and four cuts of one unit at one price. The lots added up
// from the call of the cuts to the notice of the last one.
std::uint64_t cuts(NativeEventRetention retention) {
    std::vector<Bar> bars;
    for (int i = 0; i < 4; ++i) bars.push_back({100, 103, 98, 101, 1, T + int64_t(i) * 60000});
    Host host;
    TradeWork work;
    std::uint64_t called = 0, told = 0;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1)
            for (int i = 0; i < 3; ++i) put(h, tx(2));
        if (h.calculations != 2) return;
        REQUIRE(h.lots().size() == 3);
        called = work.lot_sums;
        for (int i = 0; i < 4; ++i) put(h, reduce(1));
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent&) {
        if (h.notified.size() == 7) told = work.lot_sums;
    };
    auto setup = spec("account-lot-sums");
    setup.event_retention = retention;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    {
        struct Borrowed {
            TradeWork* before;
            ~Borrowed() { TradeWork::active = before; }
        } borrowed{std::exchange(TradeWork::active, &work)};
        host.run(bars.data(), static_cast<int>(bars.size()));
    }
    completed(host);
    REQUIRE(host.notified.size() == 7 && host.lots().size() == 1);
    return told - called;
}

} // namespace

int main() {
    // Every kept row has the equity behind its fill, so each cut adds up the lots that
    // are left: three, two, two and one. A run that keeps no rows does without.
    test("cuts at one price", [] {
        CHECK(cuts(NativeEventRetention::Full) == cuts(NativeEventRetention::Window) + 8);
    });
    for (const bool quiet : {true, false})
        for (const bool margin : {false, true})
            for (const int bars : {100, 400}) {
                const std::string name = std::to_string(bars) + (quiet ? " quiet" : " full")
                    + (margin ? " bars with a margin" : " bars");
                test(name.c_str(), [&] {
                    const auto looks = program(bars, quiet, margin);
                    std::printf("%s: %llu\n", scenario, static_cast<unsigned long long>(looks));
                    CHECK(looks == 0);
                });
            }
    std::printf("test_native_account_lot_walk: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
