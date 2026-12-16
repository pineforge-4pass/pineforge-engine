// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include "native_current_fixture.hpp"

#include <limits>
#include <optional>

namespace {
using namespace pineforge;

// The symbol declares no grid. Both books keep whole machine units.
constexpr double fine = 0.000000005;
constexpr double coarse = 0.12;

void native_entry(double requested, double expected) {
    r4_test::Host host;
    host.beginning = [requested, expected](r4_test::Host& h) {
        const auto result = h.submit(r4_test::tx(requested));
        CHECK(result.handle.has_value() == (expected > 0.0));
    };
    r4_test::run(host, r4_test::spec("missing-quantity-step"), {10.0});
    r4_test::completed(host);
    const auto state = host.native_state();
    REQUIRE(state.spec);
    CHECK(!state.spec->quantity_grid);
    CHECK(host.physical_position().signed_units == expected);
}

struct Entry final : source::PineStrategyHost {
    explicit Entry(double requested) : size(requested) {
        configure_pine_strategy({});
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("buy", true, none, none, size);
    }

    double size;
};

void pine_entry(Entry& host, double expected, std::optional<double> grid = {}) {
    const Bar bars[] = {{10, 10, 10, 10, 1, 60000}, {10, 10, 10, 10, 1, 120000}};
    host.run(bars, 2, "1", "1");
    REQUIRE(host.last_error().empty());
    REQUIRE(host.script_bars_processed() == 2);
    const auto state = host.native_state();
    REQUIRE(state.spec);
    CHECK(state.spec->quantity_grid == grid);
    CHECK(host.live_position_size() == expected);
}
} // namespace

int main() {
    r4_test::test("native sub-unit", [] {
        // the size is a whole count of 1e-8 units, cut by floor; the double is count x 1e-8
        native_entry(fine, 0.0);
    });
    r4_test::test("native coarse decimal", [] {
        // the size is a whole count of 1e-8 units, cut by floor; the double is count x 1e-8
        native_entry(coarse, 0.12000000000000001);
    });
    r4_test::test("Pine sub-unit", [] {
        // Rule: "a commission splits, and a cut size is kept, in whole units of 0.00000001"
        Entry host(fine);
        pine_entry(host, 0.0);
        CHECK(host.physical_position().lot_count == 0);
    });
    r4_test::test("Pine coarse decimal", [] {
        Entry host(coarse);
        // the size is 12,000,000 whole 1e-8 units; the double is count x 1e-8
        pine_entry(host, 0.12000000000000001);
    });
    r4_test::test("declared quantity step", [] {
        Entry host(0.25678);
        host.set_syminfo_metadata("qty_step", 0.001);
        pine_entry(host, 0.256, 0.001);
    });
    r4_test::test("minimum contract alone", [] {
        Entry host(0.25678);
        host.set_syminfo_metadata("mincontract", 0.01);
        pine_entry(host, 0.25, 0.01);
    });
    return r4_test::failures == 0 ? 0 : 1;
}
