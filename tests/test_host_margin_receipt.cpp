#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;

class Host final : public source::PineStrategyHost {
public:
    Host() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.margin_short = 50;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double market = std::numeric_limits<double>::quiet_NaN();
        if (!pine_bar_index()) strategy_entry("sale", false, market, market, 20);
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.definition->origin != no::RequestOrigin::KernelLiquidation) return;
        ++fills;
        for (const auto& row : native_events(fill.ordinal)) {
            if (!row.command) continue;
            const auto* call = std::get_if<no::MarginCallEvent>(&*row.command);
            if (!call) continue;
            ++receipts;
            // expectation corrected: required 1010 -> 959.5, because the event tells what the sale
            // leaves (native_order.hpp, MarginCallEvent): half of 19 * 101.
            linked = call->applied.ordinal == fill.ordinal && call->handle() == fill.handle()
                && call->id == fill.request().label && call->bar_time_ms == 180000
                && call->units == 1 && call->fill_price == 101
                && call->equity == 980 && call->required == 959.5;
        }
    }

    void on_native_margin_call(const no::MarginCallEvent& call) override {
        ++notices;
        ordered = linked && call.ticket && call.fill_price == 101;
    }

    int fills = 0, receipts = 0, notices = 0;
    bool linked = false, ordered = false;
};

// Keeps every notice.
class Caller : public source::PineStrategyHost {
public:
    Caller(double capital, bool by_id) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = 10;
        config.margin_short = 50;
        config.pyramiding = 2;
        config.close_entries_rule_any = by_id;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_native_margin_call(const no::MarginCallEvent& call) override {
        calls.push_back(call);
        level = native_liquidation_price().value_or(0.0);
    }

    bool told(const char* expected, bool as_expected) const {
        if (as_expected) return true;
        std::cerr << "Expected " << expected << "; status " << last_run_status() << ' ' << last_error()
                  << '\n';
        for (const auto& call : calls)
            std::cerr << "  units " << call.units << " at " << call.mark << ", equity " << call.equity
                      << ", required " << call.required << ", level " << call.liquidation_price
                      << ", position " << call.position_before << " to " << call.position_after << '\n';
        return false;
    }

    static constexpr double market = std::numeric_limits<double>::quiet_NaN();
    std::vector<no::MarginCallEvent> calls;
    double level = 0; // what the script reads itself while it is told
};

// Under ANY a call sells from every lot, one sale behind the other (docs/order-machine.md,
// 21). Each notice tells what its own sale leaves.
class TwoLots final : public Caller {
public:
    TwoLots() : Caller(1114, true) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("a", false, market, market, 10);
        if (pine_bar_index() == 1) strategy_entry("b", false, market, market, 10);
    }
};

bool two_lots() {
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {100, 100, 100, 100, 1, 120000},
                        {100, 108, 100, 100, 1, 180000}};
    // At 108 the shorts of ten have lost 160 of 1,114. The other 954 don't cover half of
    // 20 * 108, which is 1,080. The 126 that are missing are half of two units and a rest, so
    // four times two are bought back for each lot. The money stays 954 at that price.
    struct Row { double required, level, before, after; };
    constexpr Row rows[] = {
        // Half of 12 * 108. At 125 it is 1,114 - 64 - 12 * 25 = 750, half of 12 * 125.
        {648, 125, -20, -12},
        // Half of 4 * 108. At 231 it is 1,114 - 128 - 4 * 131 = 462, half of 4 * 231.
        {216, 231, -12, -4},
    };
    TwoLots host;
    host.run(bars, 3, "1", "1");
    bool ok = !host.last_run_status() && host.calls.size() == std::size(rows);
    for (std::size_t i = 0; ok && i < std::size(rows); ++i) {
        const auto& call = host.calls[i];
        const auto& row = rows[i];
        ok = call.side == no::Side::Short && call.mark == 108 && call.units == 8 && call.equity == 954
            && call.required == row.required && call.liquidation_price == row.level
            && call.position_before == row.before && call.position_after == row.after;
    }
    return host.told("one notice behind each of two sales", ok);
}

// With 30 units held and a limit of 10 on the position the next entry has -20 units, and it opens
// a lot of that size on its own side (docs/order-machine.md). The 30 are sold before it trades,
// so its lot stands alone.
class BelowZero final : public Caller {
public:
    BelowZero() : Caller(1144, false) {}

    void on_source_bar(const Bar&) override {
        set_pine_risk_max_position_size(10);
        if (pine_bar_index() == 0) strategy_order("first", true, 30);
        if (pine_bar_index() != 1) return;
        strategy_entry("below", true, 100, market, 5);
        strategy_order("out", false, 30);
    }
};

// Such a position loses when the price rises. Its notice counts it like a short one: below zero,
// and with the margin of that side.
bool below_zero() {
    const Bar bars[] = {{110, 110, 110, 110, 1, 60000}, {110, 110, 110, 110, 1, 120000},
                        {110, 110, 100, 100, 1, 180000}, {100, 108, 100, 100, 1, 240000}};
    BelowZero host;
    host.run(bars, 4, "1", "1");
    bool ok = !host.last_run_status() && host.calls.size() == 1;
    if (ok) {
        // At 108 the lot from 100 has lost 160 of 1,144. The other 984 don't cover half of
        // 20 * 108, which is 1,080. The 96 that are missing are half of one unit and a rest, so
        // four are bought, and half of 16 * 108 is 864. At 113 the money is
        // 1,144 - 20 * 13 + 4 * 5 = 904, half of 16 * 113.
        const auto& call = host.calls.front();
        ok = call.side == no::Side::Short && call.mark == 108 && call.equity == 984
            && call.required == 864 && call.liquidation_price == 113
            && call.position_before == -20 && call.position_after == -16;
    }
    return host.told("one notice of a call on -20 units", ok);
}

class TwoPrices final : public Caller {
public:
    TwoPrices() : Caller(112, false) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("a", true, market, market, 14);
        if (pine_bar_index() == 1) strategy_entry("b", true, market, market, 1);
    }
};

// The notice has the price at which the money ends from the account, like the script's own
// question. At 28 the 14 units from 33 and the one from 34 have lost 76 of 112. The other 36
// don't cover a tenth of 15 * 28, which is 42. The 6 that are missing are the margin of two
// units and a rest, so eight are sold, and 72 are settled. 6 * 33 + 34 = 232 is paid for the
// seven left: 72 - 232 + 7 * p is a tenth of 7 * p at 160 / 6.3. As doubles 232 / 7 times 7 is
// one last bit more than 232, so the average price would give another level.
bool level_of_the_account() {
    const Bar bars[] = {{33, 33, 33, 33, 1, 60000}, {33, 33, 33, 33, 1, 120000},
                        {34, 34, 28, 34, 1, 180000}};
    TwoPrices host;
    host.run(bars, 3, "1", "1");
    const bool ok = !host.last_run_status() && host.calls.size() == 1 && host.calls.front().units == 8
        && host.calls.front().liquidation_price == 160 / (7 * .9)
        && host.calls.front().liquidation_price == host.level;
    return host.told("the level that the account says", ok);
}

// The call gets its number in the middle of the account's step. An order that the program sends there is
// refused, and the call trades as if nobody had asked: one unit, as below.
class Early final : public Caller {
public:
    Early() : Caller(1000, false) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("sale", false, market, market, 20);
    }

    void margin_call_issued(std::uint64_t) override {
        try {
            submit_market({no::Flatten{}, "own", ""});
        } catch (const std::runtime_error&) {
            ++refused;
        }
    }

    int refused = 0;
};

bool order_inside_a_step() {
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {100, 100, 100, 100, 1, 120000},
                        {100, 101, 100, 100, 1, 180000}};
    Early host;
    host.run(bars, 3, "1", "1");
    return host.told("an order refused as the call gets its number, then a call of one unit",
                     !host.last_run_status() && host.refused == 1 && host.calls.size() == 1
                         && host.calls.front().units == 1);
}
}

int main() {
    const bool each_lot = two_lots(), signed_right = below_zero(), one_level = level_of_the_account(),
               refused = order_inside_a_step();
    // At 101 the short has lost 20 and needs half of 2020.
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {100, 100, 100, 100, 1, 120000},
                        {100, 101, 100, 100, 1, 180000}};
    Host host;
    host.run(bars, 3, "1", "1");
    if (host.last_run_status() || host.fills != 1) {
        std::cerr << "NOT COMPARED: status " << host.last_run_status() << "/0, liquidations "
                  << host.fills << "/1: " << host.last_error() << '\n';
        return 1;
    }
    if (host.receipts == 1 && host.notices == 1 && host.ordered)
        return each_lot && signed_right && one_level && refused ? 0 : 1;
    std::cerr << "Expected one linked receipt before notice; receipts " << host.receipts
              << ", notices " << host.notices << ", ordered " << host.ordered << '\n';
    return 1;
}
