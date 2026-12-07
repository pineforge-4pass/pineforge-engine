#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;

constexpr double capital = 100'000.0;
constexpr double base_qty = 100.0;
constexpr double limit = 100.0;
constexpr double market = std::numeric_limits<double>::quiet_NaN();

struct Row {
    const char* name;
    bool base_long;
    double percent;
    CommissionType kind;
    double fee;
    double call_equity;
    double unit_cost;
    int change_bar = -1;
    double live_percent = 0;
};

class Entry final : public source::PineStrategyHost {
public:
    explicit Entry(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        // Fund the base ticket at 110 so the fixed percent rows keep the same
        // call equity. At 0.1%, one lot separates including and omitting the fee.
        if (row.kind == CommissionType::PERCENT)
            config.initial_capital += base_qty * 110.0 * row.fee / 100.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = row.percent;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = 0.0;
        config.commission_type = static_cast<int>(row.kind);
        config.commission_value = row.fee;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar& bar) override {
        const int index = pine_bar_index();
        if (index == row_.change_bar) {
            auto& live = fixture_configuration();
            live.commission_type = static_cast<int>(CommissionType::PERCENT);
            live.commission_value = row_.live_percent;
        }
        switch (index) {
        case 0: strategy_entry("base", row_.base_long, market, market, base_qty); break;
        case 2:
            call_equity = current_equity() + open_profit(bar.close);
            strategy_entry("limit", true, limit);
            break;
        case 5: strategy_close_all(); break;
        }
    }

    double call_equity = market;

private:
    Row row_;
};

bool check(const Row& row, const char* variant = "") {
    constexpr std::int64_t start = 1'893'456'000'000LL, minute = 60'000;
    const Bar bars[] = {
        {110, 110, 110, 110, 1, start},
        {110, 110, 110, 110, 1, start + minute},
        {110, 110, 110, 110, 1, start + 2 * minute},
        {110, 120, 110, 120, 1, start + 3 * minute},
        {120, 120,  99, 101, 1, start + 4 * minute},
        {101, 101, 101, 101, 1, start + 5 * minute},
        {101, 101, 101, 101, 1, start + 6 * minute},
    };
    Entry script(row);
    script.run(bars, 7, "1", "1", false);
    if (script.last_run_status() != 0 || !script.last_error().empty()
        || script.closed_trade_count() != 2 || script.call_equity != row.call_equity) {
        std::printf("NOT COMPARED %s%s: status %d/0, error '%s'/'', trades %zu/2, "
                    "call equity %.17g/%.17g (actual/expected)\n", row.name, variant,
                    script.last_run_status(), script.last_error().c_str(), script.closed_trade_count(),
                    script.call_equity, row.call_equity);
        return false;
    }
    const auto base = script.get_trade(0);
    const auto entry = script.get_trade(1);
    if (base.entry_id != "base" || base.is_long != row.base_long || base.qty != base_qty
        || base.entry_bar_index != 1 || base.entry_price != 110
        || base.exit_bar_index != (row.base_long ? 6 : 4)
        || entry.entry_id != "limit" || !entry.is_long || entry.entry_bar_index != 4
        || entry.entry_price != limit || entry.exit_bar_index != 6) {
        std::printf("NOT COMPARED %s%s: base %s long=%d qty=%g bars=%d:%d price=%g "
                    "(expected base long=%d qty=100 bars=1:%d price=110); "
                    "entry %s long=%d bars=%d:%d price=%g (expected limit long=1 bars=4:6 price=100)\n",
                    row.name, variant, base.entry_id.c_str(), base.is_long, base.qty, base.entry_bar_index,
                    base.exit_bar_index, base.entry_price, row.base_long, row.base_long ? 6 : 4,
                    entry.entry_id.c_str(), entry.is_long, entry.entry_bar_index,
                    entry.exit_bar_index, entry.entry_price);
        return false;
    }
    const double want = std::floor((row.percent / 100.0 * row.call_equity) / row.unit_cost);
    std::printf("%s %s%s: opening qty %.17g, expected %.17g\n",
                entry.qty == want ? "PASS" : "FAIL", row.name, variant, entry.qty, want);
    return entry.qty == want;
}
} // namespace

int main() {
    const Row rows[] = {
        // #1346: a resting limit entry at 25% of equity under a 0.1% commission, filled as a
        // same-side add. The expected quantity is floor(pct x call-bar equity / (limit x 1.001))
        // to the quantity step; the form without the commission term gives another quantity.
        // No TradingView side: no dated capture with owned scripts exists for this
        // commission form, so the value is the #1346 rule, not a measured one.
        {"percent add", true, 25, CommissionType::PERCENT, 0.1, capital, 100.1},
        // #1346: a resting limit entry at 3.5% of equity under a 0.1% commission, filled as a
        // reversal. The expected quantity is the same commission form; the form without the
        // commission term gives another quantity.
        // No TradingView side: no dated capture with owned scripts exists for this
        // commission form, so the value is the #1346 rule, not a measured one.
        {"percent reversal", false, 3.5, CommissionType::PERCENT, 0.1, capital, 100.1},
        // #1346: a resting limit entry at 25% of equity under a 2.5% commission, filled as a
        // same-side add. The expected quantity is floor(pct x call-bar equity / (limit x 1.025));
        // the form without the commission term gives another quantity.
        // No TradingView side: no dated capture with owned scripts exists for this
        // commission form, so the value is the #1346 rule, not a measured one.
        {"higher percent add", true, 25, CommissionType::PERCENT, 2.5, capital, 102.5},
        // #1346: cash per contract 1 at 100% of equity, filled as a same-side add. The
        // expected quantity is floor(pct x call-bar equity / (limit + 1)); the base already
        // sized this case so, and the ticket already paid 100.
        // No TradingView side: no dated capture with owned scripts exists for this
        // commission form, so the value is the #1346 rule, not a measured one.
        {"cash per contract", true, 100, CommissionType::CASH_PER_CONTRACT, 1, capital - 100, 101},
        // #1346, no commission. No TradingView side: a derived row; the expected value,
        // pct x call-bar equity / limit, follows from the percent form above at a zero
        // rate and from rule P without a commission (measured on TradingView with owned
        // scripts, 2026-12-07, at margin 0, adds and reversals alike: the P rows of
        // test_percent_limit_placement_fit.cpp). The base already sized this case so.
        {"no commission", true, 25, CommissionType::PERCENT, 0, capital, 100},
        // No TradingView side: a host-only fee switch; TradingView fixes the
        // commission for the run, so a fee changed while the order rests has no
        // TradingView counterpart.
        // The base pays 1% on 100 units at 110: 100,110 - 110 leaves 100,000.
        // The fee rises to 2.5% while the order rests. Default sizing reserves
        // the run's 1%: 25% of 100,000 is 25,000, and 25,000 / 101 floors to
        // 247 units. Using the later fee at the limit of 100 would give 243.
        {"percent changed while resting", true, 25, CommissionType::PERCENT, 1,
         capital, 101, 3, 2.5},
    };
    bool ok = true;
    for (const auto& row : rows) {
        ok &= check(row);
        if (row.kind == CommissionType::PERCENT && row.fee > 0 && row.change_bar < 0) {
            // No TradingView side: a host-only fee switch from a free cash ticket to
            // a percent fee at bar 1; TradingView fixes the commission for the run.
            // expectation corrected: 249 -> 250, 34 -> 35 and 243 -> 250,
            // because these setups switch from a free cash ticket to percent
            // before the call, but the run has no percent fee to reserve.
            ok &= check({row.name, row.base_long, row.percent, CommissionType::CASH_PER_ORDER,
                         0, capital, limit, 1, row.fee}, " after a free ticket");
        }
    }
    return ok ? 0 : 1;
}
