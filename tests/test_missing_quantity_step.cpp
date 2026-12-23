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
        source::PineStrategyConfig config;
        config.initial_capital = 20'000'000; // Even 1,428,571 units at 10 fit.
        configure_pine_strategy(config);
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

struct Buyer final : source::PineStrategyHost {
    enum Plan { Hold, Repeat, Explicit };
    Plan plan;
    double quote = 0;

    Buyer(Plan plan, double capital, QtyType kind = QtyType::PERCENT_OF_EQUITY, double value = 100)
        : plan(plan) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_type = static_cast<int>(kind);
        config.default_qty_value = value;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (plan == Hold && i != 0) return;
        if (i == 6) return; // Last close fills here.
        if (i % 2) {
            strategy_close("buy");
        } else if (plan == Explicit) {
            strategy_order("buy", true, current_equity() / bar.close);
        } else {
            quote = default_entry_qty(bar.close);
            strategy_entry("buy", true);
        }
    }
};

void round_trips(Buyer::Plan plan, bool declared = false) {
    Buyer host(plan, 100000.00006);
    if (declared) host.set_syminfo_metadata("qty_step", 1e-8);
    Bar bars[7];
    for (int i = 0; i < 7; ++i)
        bars[i] = {1000, 1000, 1000, 1000, 1, (i + 1) * 60000};
    host.run(bars, 7, "1", "1");
    REQUIRE(host.last_error().empty());
    REQUIRE(host.script_bars_processed() == 7);
    // Default: 100000.0001 / 1000 = 100.0000001. Supplied: 100000.00006 / 1000
    // = 100.00000006. Both cost 100000.0001 after rounding on a declared
    // 1e-8 grid, above the account. Cutting to 0.001 buys 100 for 100000.
    REQUIRE(host.trade_count() == (declared ? 0 : 3));
    for (int i = 0; i < host.trade_count(); ++i)
        CHECK(host.get_trade(i).qty == 100);
    CHECK(host.live_position_size() == 0);
}

void low_after_entry(bool declared) {
    Buyer host(Buyer::Hold, 100000);
    if (declared) host.set_syminfo_metadata("qty_step", 1e-8);
    const Bar bars[] = {
        {900, 900, 900, 900, 1, 60000}, {900, 900, 900, 900, 1, 120000},
        {900, 900, 899, 900, 1, 180000}, {900, 900, 900, 900, 1, 240000},
    };
    host.run(bars, 4, "1", "1");
    REQUIRE(host.last_error().empty());
    REQUIRE(host.script_bars_processed() == 4);
    if (declared) {
        // 100000 / 900 -> 111.11111111. At 899 the requirement rounds from
        // 99888.88888789 to 99888.88889 > 99888.88888889 equity. Less than
        // one step covers the shortfall, so the call sells one whole unit.
        REQUIRE(host.trade_count() == 1);
        CHECK(host.get_trade(0).exit_comment == "Margin call");
        CHECK(host.get_trade(0).qty == 1);
        CHECK(host.live_position_size() == 11'011'111'111 * 1e-8);
    } else {
        // 100000 / 900 -> 111.111 at 0.001. Cost 99999.9 leaves 0.1 at
        // every mark, including 899: no sale, still 111.111 units.
        CHECK(host.trade_count() == 0);
        CHECK(host.live_position_size() == 11'111'100'000 * 1e-8);
    }
}
} // namespace

int main() {
    r4_test::test("whole account at a flat price", [] { round_trips(Buyer::Repeat); });
    r4_test::test("equity divided by close in a plain order", [] { round_trips(Buyer::Explicit); });
    r4_test::test("a lower low leaves the full position", [] { low_after_entry(false); });
    r4_test::test("declared hundred-millionths keep the refusal", [] { round_trips(Buyer::Repeat, true); });
    r4_test::test("declared hundred-millionths keep the call", [] { low_after_entry(true); });
    r4_test::test("entry size without a step", [] {
        // Floor at the indicated decimal place, then count in hundred-millionths.
        struct Row { double requested, expected; };
        const Row rows[] = {
            {54.79031745, 5'479'030'000 * 1e-8},    // 0.0001 -> 54.7903
            {99.99999999, 9'999'990'000 * 1e-8},    // 0.0001 -> 99.9999
            {1428571.428571, 1428571},              // 1 -> discard only .428571
            {1234567, 1234567},                     // 1 -> already whole
            {1234567.89, 1234567},                  // 1 -> discard only .89
            {999999.5, 999999},                     // 1 -> discard .5
            {0.0123456789, 1'234'560 * 1e-8},       // 0.0000001 -> 0.0123456
            {0.000123456789, 12'345 * 1e-8},        // 1e-8 -> 0.00012345
            {1000, 1000},                           // 0.01 -> already whole
            {1, 1},                                 // 0.00001 -> already whole
        };
        for (const auto& row : rows) {
            Entry host(row.requested);
            pine_entry(host, row.expected);
        }
    });
    r4_test::test("default quote agrees with the next entry", [] {
        const Bar bars[] = {{3, 3, 3, 3, 1, 60000}, {3, 3, 3, 3, 1, 120000}};
        for (const auto kind : {QtyType::CASH, QtyType::FIXED}) {
            // Cash 1000 / 3 = 333.333... and fixed 333.3339 both cut at
            // 0.001 to 333.333, or 33,333,300,000 book units.
            Buyer host(Buyer::Hold, 10000, kind, kind == QtyType::CASH ? 1000 : 333.3339);
            host.run(bars, 2, "1", "1");
            REQUIRE(host.last_error().empty());
            REQUIRE(host.script_bars_processed() == 2);
            CHECK(host.quote == 33'333'300'000 * 1e-8);
            CHECK(host.live_position_size() == host.quote);
        }
    });
    r4_test::test("native sub-unit", [] {
        // the size is a whole count of 1e-8 units, cut by floor
        native_entry(fine, 0.0);
    });
    r4_test::test("native coarse decimal", [] {
        // the size is a whole count of 1e-8 units, cut by floor
        // expectation corrected: 0.12000000000000001 -> 0.12, because each count of a native run "reads
        // as the `double` next to its decimal" (docs/pages/native-engine.md, "How the account reckons").
        native_entry(coarse, 0.12);
    });
    r4_test::test("native decimal on a declared step", [] {
        r4_test::Host host;
        host.beginning = [](r4_test::Host& h) { r4_test::put(h, r4_test::tx(0.12)); };
        auto spec = r4_test::spec("native-declared-step");
        spec.quantity_grid = 0.01;
        r4_test::run(host, spec, {10.0});
        r4_test::completed(host);
        const auto fills = r4_test::events<native_order::ExecutionAppliedEvent>(host);
        REQUIRE(fills.size() == 1);
        // expectation corrected: 12,000,000 × 1e-8 -> 0.12, because of the same sentence, which holds
        // "with a `quantity_grid` and without one".
        constexpr double reported = 0.12;
        CHECK(fills.front().opened_units == reported);
        const auto lots = host.native_open_lots(10.0);
        REQUIRE(lots.size() == 1);
        CHECK(lots.front().signed_units == reported);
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
