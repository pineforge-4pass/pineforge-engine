#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

struct Fill {
    std::string label;
    int bar;
    double price, closed, opened;
};

struct Reversal final : source::PineStrategyHost {
    Reversal(double units, double level) : qty(units), limit(level) {
        source::PineStrategyConfig config;
        config.initial_capital = 2100;
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(5);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("held", true, omitted, omitted, 2);
        if (pine_bar_index() == 1) {
            strategy_entry("turn", false, limit, omitted, qty);
            queued = pending_order_count();
        }
        if (pine_bar_index() == 2) remaining = pending_order_count();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back({event.request().label, event.interval_index(), event.resolved_price,
                         event.closed_units, event.opened_units});
    }

    double qty, limit;
    int queued = -1, remaining = -1;
    std::vector<Fill> fills;
};

bool check(double qty, double limit, double open, int queued,
           const std::vector<Fill>& expected, double position) {
    const Bar bars[] = {
        {100, 100, 100, 100, 1,  900'000},
        {100, 100, 100, 100, 1, 1'800'000},
        {open, open, open, open, 1, 2'700'000},
    };
    Reversal host(qty, limit);
    host.run(bars, 3, "15", "15");
    // Derived from recorded rules 4, 15, 16, 19, 20 (order model v5); reading pending
    // One seed, then each executed turn closes exactly one trade.
    if (!host.last_error().empty() || host.fills.size() != expected.size()
        || host.closed_trade_count() != expected.size() - 1) {
        std::cerr << "NOT COMPARED qty " << qty << " limit " << limit << " open " << open
                  << ": error '" << host.last_error() << "'/'' fills " << host.fills.size()
                  << '/' << expected.size() << " closed trades " << host.closed_trade_count()
                  << '/' << expected.size() - 1 << '\n';
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = host.fills[i];
        const auto& e = expected[i];
        if (a.label != e.label || a.bar != e.bar || a.price != e.price
            || a.closed != e.closed || a.opened != e.opened) {
            std::cerr << "FAIL fill " << i << ": " << a.label << ' ' << a.bar << '@' << a.price
                      << " closed/opened " << a.closed << '/' << a.opened << " expected "
                      << e.label << ' ' << e.bar << '@' << e.price << " closed/opened "
                      << e.closed << '/' << e.opened << '\n';
            return false;
        }
    }
    // Derived from recorded rules 19, 20 (order model v5); reading pending
    if (host.queued != queued || host.remaining != 0 || host.live_position_size() != position) {
        std::cerr << "FAIL qty " << qty << " limit " << limit << " open " << open
                  << ": pending at call/after open " << host.queued << '/' << host.remaining
                  << " position " << host.live_position_size() << " expected " << queued
                  << "/0 position " << position << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Derived from recorded rules 4, 13, 16 (order model v5); reading pending
    const Fill held{"held", 1, 100, 0, 2};
    // Same outcome as the TradingView capture described in #1378 C1 (an oversized
    // market turn closes under the reversal name without opening a short);
    // these values are synthetic, not from that capture.
    // Derived from recorded rules 4, 15, 19, 20 (order model v5); reading pending
    // 5 * 100 * 5 > 2100. The remaining two-unit sale has no price ceiling.
    bool ok = check(5, omitted, 106, 1, {held, {"turn", 2, 106, 2, 0}}, 0);
    // Derived from recorded rules 19, 20 (order model v5); reading pending
    // For four units the ceiling is 2100 / 5 / 4 = 105. The quote fails.
    ok &= check(4, 106, 106, 0, {held}, 2);
    // Derived from recorded rules 13, 19, 20 (order model v5); reading pending
    // A 105 quote passes. The gap fails even though marking the long at
    // 106 would raise equity to 2160, more than the 2120 needed there.
    ok &= check(4, 105, 106, 1, {held}, 2);
    // Derived from recorded rules 4, 13, 15, 16, 19, 20 (order model v5); reading pending
    // Equality at both tests admits the whole six-unit sale.
    ok &= check(4, 105, 105, 1, {held, {"turn", 2, 105, 2, -4}}, -4);
    return ok ? 0 : 1;
}
