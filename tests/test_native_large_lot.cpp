#include "native_current_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace r4_test;

int main() {
    for (const double side : {1.0, -1.0}) {
        test(side > 0 ? "a margin call sells a part of a large long"
                      : "a margin call covers a part of a large short", [side] {
            // Three orders of 80e6 units trade at 100, then the price goes 50 against them. Half of
            // the position's worth has to stay as margin, and the call makes up for what is missing.
            // Long: 15.5e9 - 240e6 * 50 = 3.5e9 is there, 240e6 * 50 / 2 = 6e9 is due. The call is
            // for 2.5e9 / (50 / 2) = 100e6 units.
            // Short: 22.5e9 - 240e6 * 50 = 10.5e9 is there, 240e6 * 150 / 2 = 18e9 is due. The call
            // is for 7.5e9 / (150 / 2) = 100e6 units.
            // These are 10^16 steps of 0.00000001, and a double tells 2^53 of them apart, about 9 * 10^15.
            Host host;
            host.calculation = [side](Host& h) {
                if (h.calculations > 1) return;
                for (int i = 0; i < 3; ++i) apply(h, put(h, tx(side * 80000000)));
            };
            auto setup = spec("part-of-a-large-position");
            setup.initial_capital = side > 0 ? 15.5e9 : 22.5e9;
            setup.quantity_grid = 1e-8;
            setup.margin = NativeMarginModel{0, 0, 0.5, 0.5, 1};
            const double against = 100 - side * 50;
            run(host, setup, {100, against, against});
            completed(host);
            const auto calls = events<no::MarginCallEvent>(host);
            REQUIRE(calls.size() == 1);
            CHECK(calls.front().units == 100000000);
            CHECK(host.physical_position().signed_units == side * 140000000);
            REQUIRE(host.lots().size() == 2);
            CHECK(host.lots().front().qty == 60000000);
        });
    }
    test("a large close trades when another one has moved the ends of the lots", [] {
        // When it is sent, the limit order ends with the second of three lots of 50e6 units. The
        // other close takes 10e6 first, so the limit order takes 40e6, 50e6 and 10e6.
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations > 1) return;
            for (int i = 0; i < 3; ++i) apply(h, put(h, tx(50000000)));
            auto limit = reduce(100000000);
            limit.trigger = no::Limit{110};
            put(h, limit);
            apply(h, put(h, reduce(10000000)));
        };
        auto setup = spec("moved-ends");
        setup.initial_capital = 1e11;
        setup.quantity_grid = 1e-8;
        run(host, setup, {100, 110, 110});
        completed(host);
        CHECK(events<no::MatchRejectedEvent>(host).empty());
        CHECK(host.physical_position().signed_units == 40000000);
    });
    for (const bool declared : {false, true}) {
        test(declared ? "two large lots, declared step" : "two large lots, no declared step", [declared] {
            Host host;
            host.calculation = [](Host& h) {
                if (h.calculations > 1) return;
                for (int i = 0; i < 2; ++i) apply(h, put(h, tx(50000000)));
                CHECK(h.physical_position().signed_units == 100000000);
                CHECK(apply(h, put(h, reduce(60000000))).closed_units == 60000000);
            };
            auto setup = spec("two-large-lots");
            setup.initial_capital = 1e11;
            if (declared) setup.quantity_grid = 1e-8;
            run(host, setup, {100, 100});
            completed(host);
            CHECK(host.physical_position().signed_units == 40000000);
            REQUIRE(host.lots().size() == 1);
            CHECK(host.lots().front().qty == 40000000);
        });
    }
    for (const bool at_once : {true, false}) {
        test(at_once ? "small openings beside a large lot, at once"
                     : "small openings beside a large lot, at their turn", [at_once] {
            // 200e6 units are 2 * 10^16 steps of 0.00000001. The doubles there stand about three
            // steps apart: the first two steps more show in the position, the next two don't.
            Host host;
            host.calculation = [at_once](Host& h) {
                if (h.calculations > 1) return;
                apply(h, put(h, tx(200000000)));
                for (int i = 0; i < 2; ++i) {
                    const auto small = put(h, tx(0.00000002));
                    if (at_once) apply(h, small);
                }
            };
            run(host, spec("small-beside-large"), {100, 100});
            completed(host);
            CHECK(events<no::MatchRejectedEvent>(host).empty());
            CHECK(host.physical_position().signed_units == 200000000.00000004);
            REQUIRE(host.lots().size() == 3);
            CHECK(host.lots()[1].qty == 0.00000002 && host.lots()[2].qty == 0.00000002);
        });
    }
    // Beside 200e6 units one step is a third of what two doubles stand apart, so the position and
    // a lot that it was taken from read as the large size alone. 90e9 units are 9 * 10^18 steps,
    // and the book counts up to about 9.22 * 10^18.
    // expectation corrected: refused as UnrepresentableQuantity -> traded, at once and at its turn
    // alike, because what is held and the order are added up as counts, and a size that they have
    // room for trades (docs/native-settlement.md, "Physical lots and quantities").
    struct Unseen {
        const char* order;
        double held, units;
        std::vector<double> lots, closed; // behind it
    };
    const Unseen unseen[] = {
        {"a small opening beside a large lot", 200000000, 0.00000001, {200000000, 0.00000001}, {}},
        {"a small close of a large lot", 200000000, -0.00000001, {200000000}, {0.00000001}},
        {"a large opening beside a small lot", 0.00000001, 200000000, {0.00000001, 200000000}, {}},
        {"a large turn of a small lot", 0.00000001, -200000000, {200000000}, {0.00000001}},
        {"a small opening near the end of the count", 9e10, 0.000005, {9e10, 0.000005}, {}},
        {"a small close near the end of the count", 9e10, -0.000005, {9e10}, {0.000005}}};
    for (const auto& row : unseen) {
        for (const double side : {1.0, -1.0}) {
            for (const bool at_once : {true, false}) {
                const auto name = std::string(row.order) + (side > 0 ? ", long" : ", short")
                    + (at_once ? ", at once" : ", at its turn");
                test(name.c_str(), [&] {
                    Host host;
                    host.calculation = [&](Host& h) {
                        if (h.calculations == 1) put(h, tx(side * row.held));
                        if (h.calculations != 2) return;
                        const auto order = put(h, tx(side * row.units));
                        if (at_once) apply(h, order);
                    };
                    run(host, spec("unseen-beside-large"), {100, 100, 100});
                    completed(host);
                    CHECK(events<no::MatchRejectedEvent>(host).empty());
                    std::vector<double> lots, closed;
                    for (const auto& lot : host.lots()) lots.push_back(lot.qty);
                    for (std::size_t i = 0; i < host.rows().size(); ++i) closed.push_back(host.rows()[i].qty);
                    CHECK(lots == row.lots);
                    CHECK(closed == row.closed);
                    const double after = row.units < -row.held ? -side : side;
                    CHECK(host.physical_position().signed_units
                          == after * std::max(row.held, std::abs(row.units)));
                });
            }
        }
    }
    for (const double side : {1.0, -1.0}) {
        test(side > 0 ? "more than one count of 1e-8 on a long" : "more than one count of 1e-8 on a short", [side] {
            // 6e10 units are 6e18 steps of 1e-8. Twice that is past 2^63 - 1, about 9.22e18, so
            // the book counts in steps of 1e-7 from the second order on. Version 1.16.0 trades
            // two orders of 6e10 units as well.
            Host host;
            host.calculation = [side](Host& h) {
                if (h.calculations == 1) put(h, tx(side * 6e10));
                if (h.calculations == 2) {
                    put(h, tx(side * 6e10, "market"));
                    auto stop = tx(side * 6e10, "stop");
                    stop.trigger = no::Stop{100};
                    put(h, stop);
                }
                if (h.calculations == 3) {
                    // expectation corrected: 6e10 in one lot -> 1.8e11 in three, because the
                    // unit of the book grows with the orders.
                    CHECK(h.physical_position().signed_units == side * 1.8e11);
                    CHECK(h.lots().size() == 3);
                    put(h, flat());
                }
                if (h.calculations == 4) put(h, tx(side));
            };
            run(host, spec("past-the-count"), {100, 100, 100, 100, 100});
            completed(host);
            // expectation corrected: 2 -> 0 refused, because both orders have room now.
            CHECK(events<no::MatchRejectedEvent>(host).empty());
            CHECK(host.physical_position().signed_units == side);
        });
    }
    test("a position cap above every count never binds", [] {
        Host host;
        host.calculation = [](Host& h) { apply(h, put(h, tx(1))); };
        auto setup = spec("large-cap");
        setup.max_abs_units = 1e12;
        run(host, setup, {100});
        completed(host);
        REQUIRE(host.lots().size() == 1);
        CHECK(host.lots().front().qty == 1);
    });
    return failures ? 1 : 0;
}
