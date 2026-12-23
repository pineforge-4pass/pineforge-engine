// A class derived by hand from the script host asks about its book. The machine that
// holds the script's lots answers, in the unit that they are counted in: the declared
// step, or else 0.00000001 and a larger one for very large lots (docs/native-settlement.md).
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdio>

namespace {
using namespace pineforge;

struct Expected {
    const char* name;
    double closed, opened, after;
    std::size_t lots;
    double realized, equity;
};

// Holds 3 units from 100 and 2 from 110, each times `scale`, and asks at 130.
struct Host final : source::PineStrategyHost {
    const double scale;
    int asked = 0, failures = 0;

    Host(double times, bool declared) : scale(times) {
        source::PineStrategyConfig setup;
        setup.initial_capital = 10000 * scale;
        configure_pine_strategy(setup);
        set_syminfo_mintick(1);
        if (declared) set_syminfo_metadata("qty_step", 1);
    }

    void compare(Expected row, const execution::SettlementInspection& seen,
                 const execution::AccountEffectProjection& account) {
        ++asked;
        for (double* number : {&row.closed, &row.opened, &row.after, &row.realized, &row.equity})
            *number *= scale;
        const auto applied = execution::Status::Applied;
        if (seen.status == applied && account.status == applied
            && seen.closed_units == row.closed && account.closed_units == row.closed
            && seen.opened_units == row.opened && account.opened_units == row.opened
            && seen.resulting_lot_count == row.lots && account.resulting_lot_count == row.lots
            && account.signed_units_after == row.after && account.realized_balance == row.realized
            && account.marked_equity == row.equity) return;
        ++failures;
        std::printf("FAIL %s: status %d and %d/0, closed %g/%g, opened %g/%g, after %g/%g, lots %zu/%zu, "
                    "realized %g/%g, equity %g/%g\n", row.name, int(seen.status), int(account.status),
                    seen.closed_units, row.closed, seen.opened_units, row.opened,
                    account.signed_units_after, row.after, seen.resulting_lot_count, row.lots,
                    account.realized_balance, row.realized, account.marked_equity, row.equity);
    }

    void on_source_bar(const Bar& bar) override {
        const int at = pine_bar_index();
        if (at == 0) strategy_order("A", true, 3 * scale);
        if (at == 1) strategy_order("B", true, 2 * scale);
        if (at != 3) return;
        execution::Fill fill{};
        fill.price = bar.close;
        const execution::Action all = execution::Flatten{}, part = order_action::Reduce{4 * scale};
        const execution::ReverseTo turn{-2 * scale};
        // 3 units gain 30 each, 2 units gain 20 each.
        compare({"a close of everything", 5, 0, 0, 0, 10130, 10130},
                inspect_native_settlement(all, fill), project_native_settlement_v1(all, fill));
        compare({"a close of a part", 4, 0, 1, 1, 10110, 10130},
                inspect_native_settlement(part, fill), project_native_settlement_v1(part, fill));
        compare({"a reversal", 5, -2, -2, 1, 10130, 10130},
                inspect_native_reversal_v1(turn, fill), project_native_reversal_v1(turn, fill));
    }
};
} // namespace

int main() {
    // Each order trades at the next opening.
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {100, 100, 100, 100, 1, 120000},
                        {110, 110, 110, 110, 1, 180000}, {130, 130, 130, 130, 1, 240000}};
    int failures = 0;
    for (const double scale : {1.0, 1e11}) { // 0.00000001 can't count 1e11 units
        for (const bool declared : {true, false}) {
            Host host(scale, declared);
            host.run(bars, 4, "1", "1");
            failures += host.failures;
            if (!host.last_error().empty() || host.asked != 3) {
                std::printf("not asked: error '%s', %d/3 questions\n", host.last_error().c_str(), host.asked);
                ++failures;
            }
            if (failures) {
                std::printf("FAIL with lots of %g and %g units, %s declared step\n", 3 * scale, 2 * scale,
                            declared ? "with a" : "without a");
                return 1;
            }
        }
    }
    return 0;
}
