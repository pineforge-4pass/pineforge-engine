#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.01;
constexpr std::int64_t day = 86'400'000;

// Prices are tick offsets from the rounded calling close, positive in the
// order's direction. Half the capital rounds to 10100 at ten digits. After
// reserving the 1% fee, divide 10000 by the sizing price and drop fractions.
struct Row {
    const char* name;
    double stop, limit, gap;
    int fill_bar;
    double fill, long_units, short_units;
};

// Derived, not measured: the bars and quantities are synthetic.
constexpr Row rows[]{
    // Derived from the recorded sizing rule (TradingView): market uses the slipped close.
    {"market", omitted, omitted, 75, 1, 80, 1980, 2020},
    // Derived from the recorded sizing rule (TradingView): a waiting stop uses the slipped stop.
    {"stop", 50, omitted, 75, 1, 80, 1801, 2247},
    // Derived from the recorded sizing rule (TradingView): a passed stop uses the slipped close.
    {"passed stop", -50, omitted, 75, 1, 80, 1980, 2020},
    // Derived from the recorded sizing rule (TradingView): a stop-limit uses the bare stop.
    {"stop-limit", 50, 100, 75, 1, 75, 1818, 2222},
    // Derived from the recorded sizing rule (TradingView): a better limit caps the bare stop.
    {"stop-limit with better limit", 50, 25, 75, 2, -25, 1904, 2105},
    // Derived from the recorded sizing rule (TradingView): a passed stop-limit uses the bare close.
    {"passed stop-limit", -50, 100, 75, 1, 75, 2000, 2000},
    // Derived from the recorded sizing rule (TradingView): a resting limit uses the bare limit.
    {"limit", omitted, -50, -75, 1, -75, 2222, 1818},
};

class Entry final : public source::PineStrategyHost {
public:
    Entry(const Row& row, bool buy) : row_(row), buy_(buy) {
        source::PineStrategyConfig config;
        config.initial_capital = 20'199.999998;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 50;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 1;
        config.slippage = 5;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    double price(double offset) const {
        return (500 + (buy_ ? offset : -offset)) * tick;
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0)
            strategy_entry("entry", buy_, price(row_.limit), price(row_.stop));
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        ++fills;
        bar = event.interval_index();
        units = event.opened_units;
        fill = event.resolved_price;
    }

    int fills = 0, bar = -1;
    double units = omitted, fill = omitted;

private:
    const Row& row_;
    bool buy_;
};

bool check(const Row& row, bool buy) {
    Entry entry(row, buy);
    // The half-cent close rounds to 500 ticks. When the first gap only
    // activates the stop, the next gap beats the limit on the return.
    const double gap = entry.price(row.gap), back = entry.price(-25);
    const Bar bars[]{
        {4.995, 4.995, 4.995, 4.995, 1, 4 * day},
        {gap, gap, gap, gap, 1, 5 * day},
        {back, back, back, back, 1, 6 * day},
    };
    entry.run(bars, 3, "D", "D");
    const char* side = buy ? "long" : "short";
    if (entry.last_run_status() != 0 || !entry.last_error().empty()
        || entry.script_bars_processed() != 3 || entry.fills != 1) {
        std::fprintf(stderr, "%s %s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/3 fills %d/1\n",
                     row.name, side, entry.last_run_status(), entry.last_error().c_str(),
                     static_cast<long long>(entry.script_bars_processed()), entry.fills);
        return false;
    }
    const double units = buy ? row.long_units : -row.short_units;
    const double fill = entry.price(row.fill);
    const bool ok = entry.bar == row.fill_bar && entry.fill == fill && entry.units == units;
    std::fprintf(stderr, "%s %s %s: bar %d/%d price %.17g/%.17g units %g/%g\n",
                 row.name, side, ok ? "PASS" : "FAIL", entry.bar, row.fill_bar,
                 entry.fill, fill, entry.units, units);
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        ok &= check(row, true);
        ok &= check(row, false);
    }
    return ok ? 0 : 1;
}
