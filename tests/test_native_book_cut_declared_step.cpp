// A reduction at or above what its scope holds closes exactly what is held,
// also on a declared quantity step. Lots of 0.1 and 0.2 on a step of 0.1: a
// wish of 0.1 + 0.2 summed in binary64 and a wish of 0.4 each close the three
// steps held, as a wish of 0.3 does. Both lots close whole and the position is
// flat. Once for the whole book and once for a close that names both openings.
#include "native_current_fixture.hpp"

#include <cstdio>
#include <vector>

using namespace r4_test;

namespace {

double close_held(double wish, bool named) {
    Host host;
    auto setup = spec("book-cut-declared-step");
    setup.quantity_grid = 0.1;
    double closed = 0;
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) return;
        std::vector<no::RequestHandle> openings;
        for (const double units : {0.1, 0.2}) {
            openings.push_back(put(h, tx(units)));
            apply(h, openings.back());
        }
        REQUIRE(h.lots().size() == 2);
        auto request = reduce(wish);
        if (named) request.owner = no::BindOpenings{openings, h.cycle()};
        const auto close = put(h, request);
        const auto view = h.inspect_current_execution(command(close));
        CHECK(view.settlement_readiness == ex::Status::Applied);
        CHECK(view.account.signed_units_after == 0 && view.account.resulting_lot_count == 0);
        const auto fill = apply(h, close);
        CHECK(fill.closed_units == view.account.closed_units);
        CHECK(fill.opened_units == 0 && fill.closed_trade_count == 2);
        closed = fill.closed_units;
    };
    run(host, setup, {100, 100});
    completed(host);
    CHECK(host.lots().empty() && host.physical_position().signed_units == 0);
    // Each lot closes whole: one step, then two.
    REQUIRE(host.rows().size() == 2);
    CHECK(host.rows()[0].qty == 0.1 && host.rows()[1].qty == 0.2);
    return closed;
}

} // namespace

int main() {
    for (const bool named : {false, true}) {
        test(named ? "both openings named" : "whole book", [&] {
            // A wish of 0.3 is the ordinary path; the two above it close the same.
            const double held = close_held(0.3, named);
            for (const double wish : {0.1 + 0.2, 0.4}) CHECK(close_held(wish, named) == held);
        });
    }
    std::printf("%s test_native_book_cut_declared_step: %d checks, %d failures\n",
                failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
